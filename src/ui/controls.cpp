#include "ui/controls.h"

#include <commctrl.h>

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <numeric>
#include <utility>

#include "core/i18n.h"
#include "core/text.h"
#include "ui/canvas_impl.h"
#include "ui/fuzzy.h"
#include "ui/widget_impl.h"

namespace ui {

// ---- 入力欄 ----

struct TextBox::Impl {
    TextBox* self = nullptr;
    HWND edit = nullptr;
    HFONT font = nullptr;
    int fontPx = 0;
    std::wstring placeholder;
    bool multiline = false, invalid = false;
    bool silent = false;       // setText の間は changed を出さない
    bool composing = false;    // 日本語の変換中は案内文を消す
    bool swallowChar = false;  // 処理したキーに続く WM_CHAR を捨てる
    std::shared_ptr<int> alive = std::make_shared<int>(0);

    static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR ref);
    bool keyDown(UINT vk);  // true なら EDIT に渡さない。戻ったとき this が無いことがある
    void eraseWord();
    void paintPlaceholder() const;
    void place();
};

LRESULT CALLBACK TextBox::Impl::proc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR ref) {
    auto* impl = reinterpret_cast<Impl*>(ref);
    try {
        switch (m) {
            case WM_NCDESTROY:
                RemoveWindowSubclass(h, &proc, 1);
                impl->edit = nullptr;
                break;
            case WM_KEYDOWN:
            case WM_SYSKEYDOWN:
                if (!isModifierKey(static_cast<UINT>(w)) && w != VK_PROCESSKEY && impl->keyDown(static_cast<UINT>(w))) return 0;
                break;
            case WM_CHAR:
                if (impl->swallowChar || w == VK_ESCAPE || w == VK_TAB || (w == VK_RETURN && !impl->multiline)) return 0;  // 警告音も防ぐ
                break;
            case WM_IME_STARTCOMPOSITION:
            case WM_IME_ENDCOMPOSITION:
                impl->swallowChar = false;  // Ctrl+Enter などの直後に変換を始めても、確定した文字を捨てない
                impl->composing = m == WM_IME_STARTCOMPOSITION;
                InvalidateRect(h, nullptr, TRUE);
                break;
            case WM_PAINT: {
                const LRESULT r = DefSubclassProc(h, m, w, l);
                impl->paintPlaceholder();
                return r;
            }
            default: break;
        }
    } catch (...) {
        logUiException("ui::TextBox");
        return 0;
    }
    return DefSubclassProc(h, m, w, l);
}

bool TextBox::Impl::keyDown(UINT vk) {
    const auto chord = currentChord(vk);
    if (self->onKey) {
        const std::weak_ptr<int> living = alive;
        const auto handler = self->onKey;  // 中で付け替えや破棄をされてもよいように写す
        swallowChar = true;
        if (handler(chord)) return true;
        if (living.expired()) return true;
    }
    swallowChar = chord.ctrl && !chord.alt && (vk == 'A' || vk == VK_BACK);
    if (swallowChar) {
        if (vk == 'A') {
            SendMessageW(edit, EM_SETSEL, 0, -1);
        } else {
            eraseWord();
        }
        return true;
    }
    if (vk == VK_TAB && !chord.ctrl && !chord.alt) {
        focusNextTab(edit, chord.shift);
        return true;
    }
    return false;
}

void TextBox::Impl::eraseWord() {
    DWORD start = 0, end = 0;
    SendMessageW(edit, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
    if (start == end) {
        std::wstring t(static_cast<size_t>(GetWindowTextLengthW(edit)) + 1, L'\0');
        GetWindowTextW(edit, t.data(), static_cast<int>(t.size()));
        const auto word = [&](DWORD i) { return std::iswalnum(t[i]) || t[i] == L'_' || t[i] >= 0x80; };
        while (start > 0 && std::iswspace(t[start - 1])) --start;
        if (start > 0) {
            const bool kind = word(start - 1);
            while (start > 0 && !std::iswspace(t[start - 1]) && word(start - 1) == kind) --start;
        }
        SendMessageW(edit, EM_SETSEL, start, end);
    }
    SendMessageW(edit, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L""));
}

void TextBox::Impl::paintPlaceholder() const {
    if (placeholder.empty() || composing || GetWindowTextLengthW(edit) > 0) return;
    HideCaret(edit);
    const HDC dc = GetDC(edit);
    RECT rc{};
    SendMessageW(edit, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&rc));
    const auto old = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, theme::textDim.ref());
    DrawTextW(dc, placeholder.c_str(), -1, &rc, DT_NOPREFIX | DT_END_ELLIPSIS | (multiline ? DT_WORDBREAK : DT_SINGLELINE));
    SelectObject(dc, old);
    ReleaseDC(edit, dc);
    ShowCaret(edit);
}

void TextBox::Impl::place() {
    if (!edit) return;
    if (const int size = self->px(theme::uiSize); size != fontPx) {
        const HFONT fresh = CreateFontW(-size, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                        CLEARTYPE_QUALITY, DEFAULT_PITCH, theme::uiFont);
        SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(fresh), TRUE);
        if (font) DeleteObject(font);
        font = fresh;
        fontPx = size;
    }
    RECT rc{};
    GetClientRect(self->hwnd(), &rc);
    const int side = self->px(7);
    int top = self->px(6), height = rc.bottom - 2 * top;
    if (!multiline) {
        const HDC dc = GetDC(edit);
        const auto old = SelectObject(dc, font);
        TEXTMETRICW tm{};
        GetTextMetricsW(dc, &tm);
        SelectObject(dc, old);
        ReleaseDC(edit, dc);
        height = tm.tmHeight;
        top = (rc.bottom - height) / 2;
    }
    SetWindowPos(edit, nullptr, side, top, std::max<int>(rc.right - 2 * side, 0), std::max(height, 0), SWP_NOZORDER | SWP_NOACTIVATE);
    InvalidateRect(edit, nullptr, TRUE);
}

TextBox::TextBox(HWND parent, std::string placeholder, bool multiline) : Widget(parent), impl_(std::make_unique<Impl>()) {
    impl_->self = this;
    impl_->placeholder = core::toWide(placeholder);
    impl_->multiline = multiline;
    const DWORD style = static_cast<DWORD>(WS_CHILD | WS_VISIBLE | WS_TABSTOP | (multiline ? ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN : ES_AUTOHSCROLL));
    impl_->edit = CreateWindowExW(0, L"EDIT", L"", style, 0, 0, 0, 0, hwnd(), nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!impl_->edit) return;
    SendMessageW(impl_->edit, EM_SETLIMITTEXT, 0, 0);  // 既定の 32767 文字をなくす
    SetWindowSubclass(impl_->edit, &Impl::proc, 1, reinterpret_cast<DWORD_PTR>(impl_.get()));
    impl_->place();
}

TextBox::~TextBox() {
    if (impl_->edit) {
        RemoveWindowSubclass(impl_->edit, &Impl::proc, 1);
        DestroyWindow(impl_->edit);
        impl_->edit = nullptr;
    }
    if (impl_->font) DeleteObject(impl_->font);
}

std::string TextBox::text() const {
    if (!impl_->edit) return {};
    std::wstring w(static_cast<size_t>(GetWindowTextLengthW(impl_->edit)) + 1, L'\0');
    w.resize(static_cast<size_t>(GetWindowTextW(impl_->edit, w.data(), static_cast<int>(w.size()))));
    std::erase(w, L'\r');
    return core::toUtf8(w);
}

void TextBox::setText(std::string_view utf8, bool selectAll) {
    if (!impl_->edit) return;
    std::wstring w;
    for (const wchar_t c : core::toWide(utf8)) {  // EDIT の改行は CRLF だけ。1 行の欄では空白にする
        if (c == L'\n') {
            w += impl_->multiline ? L"\r\n" : L" ";
        } else if (c != L'\r') {
            w += c;
        }
    }
    impl_->silent = true;
    SetWindowTextW(impl_->edit, w.c_str());
    impl_->silent = false;
    SendMessageW(impl_->edit, EM_SETSEL, selectAll ? 0 : w.size(), selectAll ? -1 : static_cast<LPARAM>(w.size()));
    InvalidateRect(impl_->edit, nullptr, TRUE);
}

void TextBox::setInvalid(bool invalid) {
    if (std::exchange(impl_->invalid, invalid) != invalid) invalidate();
}

void TextBox::focusInput() {
    if (impl_->edit) SetFocus(impl_->edit);
}

HWND TextBox::input() const { return impl_->edit; }

void TextBox::paint(Canvas& c) {
    const Rect area = client();
    c.fill(area, theme::panelBg);
    c.fill(area, theme::inputBg, 4);
    c.frame(area, impl_->invalid ? theme::error : focused() ? theme::accent : theme::selectionInactive, 4);
}

void TextBox::layout() { impl_->place(); }

bool TextBox::message(UINT m, WPARAM w, LPARAM l, LRESULT& result) {
    switch (m) {
        case WM_SETFOCUS:
        case WM_LBUTTONDOWN:  // 枠と文字の間を押しても入力できるように
            focusInput();
            return true;
        case WM_CTLCOLOREDIT: {
            static const HBRUSH back = CreateSolidBrush(theme::inputBg.ref());
            SetTextColor(reinterpret_cast<HDC>(w), theme::text.ref());
            SetBkColor(reinterpret_cast<HDC>(w), theme::inputBg.ref());
            result = reinterpret_cast<LRESULT>(back);
            return true;
        }
        case WM_COMMAND:
            if (!impl_->edit || reinterpret_cast<HWND>(l) != impl_->edit) return false;
            if (HIWORD(w) == EN_SETFOCUS || HIWORD(w) == EN_KILLFOCUS) {
                invalidate();
                if (HIWORD(w) == EN_SETFOCUS && onFocus) onFocus();
            }
            if (HIWORD(w) == EN_CHANGE && !impl_->silent) {
                InvalidateRect(impl_->edit, nullptr, TRUE);  // 案内文の出し入れ
                changed();
            }
            return true;
        default: return false;
    }
}

// ---- 確認と 1 行入力 ----

namespace {

constexpr float dialogPad = 20, buttonHeight = 30, inputHeight = 32;

const DialogInfo* shownDialog = nullptr;

bool ownsForeground() {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

class DialogContent : public Widget {
public:
    DialogContent(HWND frame, const DialogInfo& info, const std::string* initial) : Widget(frame, {.focusable = true}), info_(info) {
        for (const auto& b : info.buttons) buttonWidths_.push_back(std::max(measureText(b) + 28, 84.0f));
        if (initial) {
            input_ = std::make_unique<TextBox>(hwnd());
            input_->setText(*initial, true);
            input_->onKey = [this](const KeyChord& k) { return (k.vk == VK_RETURN || k.vk == VK_ESCAPE) && key(k); };
        }
        float title = 0, detail = 0;
        measureStrongParagraph(info.title, 520, Font::Title, {}, title);
        measureStrongParagraph(info.detail, 520, Font::Ui, {}, detail);
        const float buttons = std::accumulate(buttonWidths_.begin(), buttonWidths_.end(), 8.0f * static_cast<float>(buttonWidths_.size() - 1));
        width_ = std::max({title, detail, buttons, input_ ? 420.0f : 320.0f});
        titleHeight_ = measureParagraph(info.title, width_, Font::Title);
        detailHeight_ = info.detail.empty() ? 0 : std::min(measureParagraph(info.detail, width_), 420.0f);
    }

    float totalWidth() const { return width_ + 2 * dialogPad; }
    float totalHeight() const {
        return dialogPad + titleHeight_ + (detailHeight_ > 0 ? 8 + detailHeight_ : 0) + (input_ ? 12 + inputHeight : 0) + 20 + buttonHeight + dialogPad;
    }
    int count() const { return static_cast<int>(buttonWidths_.size()); }
    void focusFirst() {
        if (input_) {
            input_->focusInput();
        } else {
            focus();
        }
    }
    void finish(int button) {
        if (done) return;
        done = true;
        result = button;
        if (input_ && button == 0) value = input_->text();
    }

    bool done = false;
    int result = -1;
    std::string value;

protected:
    void paint(Canvas& c) override {
        c.fill(client(), theme::panelBg);
        float y = dialogPad;
        c.paragraph(info_.title, {dialogPad, y, width_, titleHeight_}, theme::text, Font::Title);
        y += titleHeight_ + 8;
        if (detailHeight_ > 0) {
            c.pushClip({0, y, client().w, detailHeight_});
            c.paragraph(info_.detail, {dialogPad, y, width_, detailHeight_}, theme::text);
            c.popClip();
        }
        for (int i = 0; i < count(); ++i) {
            const bool current = i == current_;
            const Rect r = button(i);
            c.fill(r, current ? theme::accent : i == hover_ ? theme::hover : theme::panelBg, 4);
            if (!current) c.frame(r, theme::selectionInactive, 4);
            c.text(info_.buttons[static_cast<size_t>(i)], r, theme::text, Font::Ui, Align::Center);
        }
    }
    void layout() override {
        if (!input_) return;
        const float y = client().h - dialogPad - buttonHeight - 20 - inputHeight;
        input_->setBounds({px(dialogPad), px(y), px(dialogPad + width_), px(y + inputHeight)});
    }
    void mouse(const MouseEvent& e) override {
        int under = -1;
        for (int i = 0; i < count(); ++i) {
            if (e.kind != MouseEvent::Kind::Leave && button(i).contains(e.x, e.y)) under = i;
        }
        if (std::exchange(hover_, under) != under) invalidate();
        if (e.button != MouseEvent::Button::Left) return;
        if (e.kind == MouseEvent::Kind::Down || e.kind == MouseEvent::Kind::DoubleClick) {
            pressed_ = under;
            if (under >= 0) current_ = under;
            invalidate();
        } else if (e.kind == MouseEvent::Kind::Up) {
            if (under >= 0 && under == pressed_) finish(under);
            pressed_ = -1;
        }
    }
    bool key(const KeyChord& k) override {
        const auto move = [&](int step) {
            current_ = (current_ + step + count()) % count();
            invalidate();
            return true;
        };
        switch (k.vk) {
            case VK_LEFT: return move(-1);
            case VK_RIGHT: return move(1);
            case VK_TAB: return !input_ && move(k.shift ? -1 : 1);  // 入力欄があるときは、欄とボタンの間を行き来する
            case VK_RETURN:
            case VK_SPACE: finish(current_); return true;
            case VK_ESCAPE: finish(-1); return true;
            default: return false;
        }
    }
    bool message(UINT m, WPARAM w, LPARAM l, LRESULT&) override {
        // 確認を出すきっかけになった Enter の押しっぱなしで、答えてしまわないように
        return m == WM_KEYDOWN && (w == VK_RETURN || w == VK_SPACE) && (l & (1 << 30));
    }

private:
    Rect button(int index) const {
        const Rect area = client();
        float x = area.w - dialogPad;
        for (int i = count() - 1; i >= index; --i) x -= buttonWidths_[static_cast<size_t>(i)] + (i == index ? 0 : 8);
        return {x, area.h - dialogPad - buttonHeight, buttonWidths_[static_cast<size_t>(index)], buttonHeight};
    }

    const DialogInfo& info_;
    std::unique_ptr<TextBox> input_;
    std::vector<float> buttonWidths_;
    float width_ = 0, titleHeight_ = 0, detailHeight_ = 0;
    int current_ = 0, hover_ = -1, pressed_ = -1;
};

struct DialogFrame {
    HWND hwnd = nullptr;
    std::unique_ptr<DialogContent> content;
};

LRESULT CALLBACK dialogProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    auto* frame = reinterpret_cast<DialogFrame*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    if (!frame) return DefWindowProcW(h, m, w, l);
    auto& content = *frame->content;
    try {
        switch (m) {
            case WM_SIZE: content.setBounds({0, 0, LOWORD(l), HIWORD(l)}); return 0;
            case WM_SETFOCUS: content.focusFirst(); return 0;
            case WM_KEYDOWN:
            case WM_SYSKEYDOWN: return SendMessageW(content.hwnd(), m, w, l);
            case WM_COMMAND:  // ボタンの番号で答える (テストの窓口から使う)
                if (w < static_cast<WPARAM>(content.count())) content.finish(static_cast<int>(w));
                return 0;
            case WM_CLOSE: content.finish(-1); return 0;
            case WM_DPICHANGED: {
                const RECT& r = *reinterpret_cast<const RECT*>(l);
                SetWindowPos(h, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
                return 0;
            }
            case WM_NCDESTROY:  // 持ち主と一緒に破棄された
                SetWindowLongPtrW(h, GWLP_USERDATA, 0);
                frame->hwnd = nullptr;
                content.finish(-1);
                return 0;
            default: break;
        }
    } catch (...) {
        logUiException("ui::confirm");
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int runDialog(HWND owner, DialogInfo info, const wchar_t* caption, const std::string* initial, std::string* value) {
    if (info.buttons.empty()) info.buttons.push_back("OK");
    closePick();
    hideTip();
    static const ATOM cls = [] {
        WNDCLASSW wc{};
        wc.lpfnWndProc = dialogProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = CreateSolidBrush(theme::panelBg.ref());
        wc.lpszClassName = L"CppEditorDialog";
        return RegisterClassW(&wc);
    }();
    const HWND root = owner ? GetAncestor(owner, GA_ROOT) : nullptr;
    MONITORINFO mi{sizeof mi, {}, {}, 0};
    GetMonitorInfoW(MonitorFromWindow(root, MONITOR_DEFAULTTOPRIMARY), &mi);
    RECT around = mi.rcWork;
    if (root && IsWindowVisible(root) && !IsIconic(root)) GetWindowRect(root, &around);

    // 閉じ方によらず、持ち主を必ず元に戻す。有効に戻してから破棄しないと、別のアプリが前に出てしまう
    struct Session {
        HWND root, lastFocus;
        const DialogInfo* outer;
        bool disabled = false;
        DialogFrame frame;
        ~Session() {
            shownDialog = outer;
            if (disabled) EnableWindow(root, TRUE);
            if (frame.hwnd) SetWindowLongPtrW(frame.hwnd, GWLP_USERDATA, 0);
            frame.content.reset();
            if (frame.hwnd) DestroyWindow(frame.hwnd);
            if (IsWindow(lastFocus)) SetFocus(lastFocus);
        }
    } session{root, GetFocus(), shownDialog, false, {}};
    auto& frame = session.frame;

    // 持ち主と同じ画面に作って、その画面の DPI で大きさを決める
    const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN, ex = WS_EX_DLGMODALFRAME;
    frame.hwnd = CreateWindowExW(ex, MAKEINTATOM(cls), caption, style, (around.left + around.right) / 2, (around.top + around.bottom) / 2, 0, 0, root,
                                 nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!frame.hwnd) return -1;
    info.hwnd = frame.hwnd;
    frame.content = std::make_unique<DialogContent>(frame.hwnd, info, initial);
    auto& content = *frame.content;
    SetWindowLongPtrW(frame.hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&frame));
    darkTitleBar(frame.hwnd);
    RECT rc{0, 0, content.px(content.totalWidth()), content.px(content.totalHeight())};
    AdjustWindowRectExForDpi(&rc, style, FALSE, ex, GetDpiForWindow(frame.hwnd));
    const LONG w = rc.right - rc.left, h = rc.bottom - rc.top;
    const LONG x = std::max(std::min((around.left + around.right - w) / 2, mi.rcWork.right - w), mi.rcWork.left);
    const LONG y = std::max(std::min((around.top + around.bottom - h) / 2, mi.rcWork.bottom - h), mi.rcWork.top);
    SetWindowPos(frame.hwnd, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);

    shownDialog = &info;
    session.disabled = root && !EnableWindow(root, FALSE);
    ShowWindow(frame.hwnd, ownsForeground() ? SW_SHOW : SW_SHOWNOACTIVATE);  // 他のアプリを使っている間は前に出ない
    content.focusFirst();

    MSG msg;
    while (!content.done) {
        const BOOL got = GetMessageW(&msg, nullptr, 0, 0);
        if (got == 0) {
            PostQuitMessage(static_cast<int>(msg.wParam));  // 外側のループへ渡す
            break;
        }
        if (got < 0) break;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (value) *value = content.value;
    return content.result;
}

}  // namespace

int confirm(HWND owner, const std::string& title, const std::string& detail, const std::vector<std::string>& buttons) {
    return runDialog(owner, {nullptr, title, detail, buttons}, core::toWide(core::tr("確認")).c_str(), nullptr, nullptr);
}

std::optional<std::string> prompt(HWND owner, const std::string& title, const std::string& initial) {
    std::string value;
    if (runDialog(owner, {nullptr, title, "", {"OK", core::tr("キャンセル")}}, core::toWide(core::tr("入力")).c_str(), &initial, &value) != 0)
        return std::nullopt;
    return value;
}

const DialogInfo* activeDialog() { return shownDialog; }

// ---- メニュー ----

namespace {

void fillMenu(HMENU menu, const std::vector<MenuItem>& items, std::vector<std::function<void()>>& actions) {
    for (const auto& item : items) {
        std::wstring text;
        for (const wchar_t c : core::toWide(item.text)) text.append(c == L'&' ? 2 : 1, c);  // & を下線の印にしない
        if (text.empty() && item.children.empty()) {
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            continue;
        }
        const UINT state = (item.enabled ? 0u : static_cast<UINT>(MF_GRAYED)) | (item.checked ? static_cast<UINT>(MF_CHECKED) : 0u);
        if (!item.children.empty()) {
            const HMENU sub = CreatePopupMenu();
            if (!sub) continue;
            fillMenu(sub, item.children, actions);
            AppendMenuW(menu, MF_POPUP | state, reinterpret_cast<UINT_PTR>(sub), text.c_str());
            continue;
        }
        actions.push_back(item.run);
        AppendMenuW(menu, MF_STRING | state, actions.size(), text.c_str());
    }
}

}  // namespace

void popupMenu(HWND owner, POINT screen, const std::vector<MenuItem>& items) {
    const HMENU menu = CreatePopupMenu();
    if (!menu) return;
    std::vector<std::function<void()>> actions;
    fillMenu(menu, items, actions);
    const int chosen = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, 0, owner, nullptr);
    DestroyMenu(menu);
    if (chosen <= 0 || static_cast<size_t>(chosen) > actions.size()) return;
    const auto run = actions[static_cast<size_t>(chosen) - 1];  // items が中で消えてもよいように写す
    if (run) run();
}

// ---- 候補の選択 ----

namespace {

// 自分の通知の中で閉じたウィンドウは、処理を抜けてから破棄する
void destroyLater(std::unique_ptr<Widget> w) {
    static std::vector<std::unique_ptr<Widget>> waiting;
    waiting.push_back(std::move(w));
    SetTimer(nullptr, 0, USER_TIMER_MINIMUM, [](HWND, UINT, UINT_PTR id, DWORD) {
        KillTimer(nullptr, id);
        const auto gone = std::exchange(waiting, {});
    });
}

class PickList : public ListView {
public:
    explicit PickList(HWND parent) : ListView(parent, {.vscroll = true}) {}
    std::function<void()> clicked;
    bool press(const KeyChord& k) { return key(k); }

protected:
    void mouse(const MouseEvent& e) override {
        ListView::mouse(e);
        const int row = static_cast<int>(std::floor((e.y + scrollPos()) / theme::rowHeight));
        if (e.kind == MouseEvent::Kind::Up && e.button == MouseEvent::Button::Left && client().contains(e.x, e.y) && row == selected()) clicked();
    }
};

class PickWindow : public Widget {
public:
    PickWindow(HWND root, HWND lastFocus, std::vector<PickItem> items, PickOptions options, std::function<void(int)> done)
        : Widget(root, {.popup = true}),
          lastFocus_(lastFocus),
          root_(root),
          items_(std::move(items)),
          options_(std::move(options)),
          done_(std::move(done)),
          input_(hwnd(), options_.placeholder),
          list_(hwnd()) {
        list_.setEmptyText(core::tr("見つかりません"));
        list_.clicked = [this] { choose(); };
        input_.changed.connect([this] { refresh(false); });
        input_.onKey = [this](const KeyChord& k) { return handleKey(k); };
        SetWindowSubclass(input_.input(), &watchFocus, 2, 0);
        refresh(true);
    }

    void open() {
        show(true);
        input_.focusInput();
        // フォーカスが移っても、持ち主のタイトルバーを薄くしない
        if (GetForegroundWindow() == hwnd()) SendMessageW(root_, WM_NCACTIVATE, TRUE, 0);
    }
    PickInfo info() const {
        PickInfo r{input_.text(), {}, list_.selected()};
        for (const int i : shown_) r.visible.push_back(items_[static_cast<size_t>(i)].text);
        return r;
    }
    HWND lastFocus() const { return lastFocus_; }
    void restoreFocus() const { SetFocus(IsWindow(lastFocus_) ? lastFocus_ : root_); }

protected:
    void paint(Canvas& c) override { c.fill(client(), theme::popupBg); }
    void layout() override {
        const Rect r = client();
        input_.setBounds({px(8), px(8), px(r.w - 8), px(8 + inputHeight)});
        list_.setBounds({0, px(48), px(r.w), px(r.h - 6)});
    }

private:
    static LRESULT CALLBACK watchFocus(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR);
    void refresh(bool first);
    void place();
    bool handleKey(const KeyChord& k);
    void choose();

    HWND lastFocus_, root_;
    std::vector<PickItem> items_;
    PickOptions options_;
    std::function<void(int)> done_;
    std::vector<int> shown_;
    TextBox input_;
    PickList list_;
};

std::unique_ptr<PickWindow> openedPick;

// 開いているウィンドウを外す。この後 activePick は空
void dismissPick() {
    auto w = std::move(openedPick);
    if (!w) return;
    w->restoreFocus();
    w->show(false);
    destroyLater(std::move(w));
}

LRESULT CALLBACK PickWindow::watchFocus(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    if (m == WM_NCDESTROY) RemoveWindowSubclass(h, &watchFocus, 2);
    const LRESULT r = DefSubclassProc(h, m, w, l);
    if (m == WM_KILLFOCUS && openedPick && openedPick->input_.input() == h) {
        try {
            destroyLater(std::move(openedPick));  // フォーカスが移っている途中なので、ウィンドウは後で片付ける
        } catch (...) {
            logUiException("ui::pick");
        }
    }
    return r;
}

void PickWindow::refresh(bool first) {
    const auto query = input_.text();
    shown_.clear();
    if (options_.filter) {
        for (const int i : options_.filter(query)) {
            if (i >= 0 && static_cast<size_t>(i) < items_.size()) shown_.push_back(i);
        }
    } else {
        std::vector<std::pair<int, int>> scored;
        for (size_t i = 0; i < items_.size(); ++i) {
            if (const int score = fuzzyScore(query, items_[i].text); score >= 0) scored.emplace_back(score, static_cast<int>(i));
        }
        std::stable_sort(scored.begin(), scored.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        for (const auto& s : scored) shown_.push_back(s.second);
    }
    list_.setRows(static_cast<int>(shown_.size()), [this](int i) {
        const auto& item = items_[static_cast<size_t>(shown_[static_cast<size_t>(i)])];
        Row r;
        r.icon = item.icon;
        r.fileIcon = item.fileIcon;
        if (item.fileIcon != FileKind::None) r.iconColor = fileKindColor(item.fileIcon);
        r.text = item.text;
        r.detail = item.detail;
        r.right = item.right;
        return r;
    });
    place();
    const auto wanted = first ? std::find(shown_.begin(), shown_.end(), options_.selected) : shown_.end();
    list_.select(shown_.empty() ? -1 : wanted == shown_.end() ? 0 : static_cast<int>(wanted - shown_.begin()));
}

void PickWindow::place() {
    RECT rc{};
    GetClientRect(root_, &rc);
    POINT origin{0, 0};
    ClientToScreen(root_, &origin);
    const int rows = std::clamp(static_cast<int>(shown_.size()), 1, 12);
    const int w = std::max(std::min(px(600), static_cast<int>(rc.right) - px(32)), px(240));
    const int x = origin.x + (rc.right - w) / 2, y = origin.y + px(theme::toolbarHeight + 8);
    setBounds({x, y, x + w, y + px(48) + px(static_cast<float>(rows) * theme::rowHeight) + px(6)});
}

bool PickWindow::handleKey(const KeyChord& k) {
    if (k.ctrl || k.alt || k.shift) return false;
    switch (k.vk) {
        case VK_UP:
        case VK_DOWN:
        case VK_PRIOR:
        case VK_NEXT: list_.press(k); return true;
        case VK_TAB: return true;
        case VK_RETURN: choose(); return true;
        case VK_ESCAPE: dismissPick(); return true;
        default: return false;
    }
}

void PickWindow::choose() {
    const int row = list_.selected();
    if (row < 0 || static_cast<size_t>(row) >= shown_.size() || openedPick.get() != this) return;
    const int index = shown_[static_cast<size_t>(row)];
    const auto done = std::move(done_);
    dismissPick();  // done の中で次の pick を開けるよう、先に閉じる
    if (done) done(index);
}

}  // namespace

void pick(HWND owner, std::vector<PickItem> items, PickOptions options, std::function<void(int index)> done) {
    hideTip();
    dismissPick();  // 元のフォーカスに戻るので、置き換えでも下の GetFocus が正しい
    openedPick = std::make_unique<PickWindow>(GetAncestor(owner, GA_ROOT), GetFocus(), std::move(items), std::move(options), std::move(done));
    openedPick->open();
}

std::optional<PickInfo> activePick() {
    if (!openedPick || !openedPick->hwnd()) return std::nullopt;
    return openedPick->info();
}

void closePick() { dismissPick(); }

// ---- 吹き出し ----

namespace {

class TipWindow : public Widget {
public:
    explicit TipWindow(HWND owner) : Widget(owner, {.popup = true}), root(owner) {}
    void open(POINT anchor, const std::string& newText, const TipOptions& newOptions) {
        text = newText;
        options = newOptions;
        MONITORINFO mi{sizeof mi, {}, {}, 0};
        GetMonitorInfoW(MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST), &mi);
        const RECT& work = mi.rcWork;
        if (!visible()) setBounds({anchor.x, anchor.y, anchor.x + 1, anchor.y + 1});  // 先に移して、その画面の DPI にする
        const float limit = std::min(640.0f, static_cast<float>(work.right - work.left) / scale()) - 2 * padX;
        float used = 0;
        const float height = measureStrongParagraph(text, limit, font(), strong(), used);
        const LONG w = px(used + 2 * padX), h = std::min<LONG>(px(height + 2 * padY), (work.bottom - work.top) / 2);
        const LONG x = std::max(std::min(anchor.x, work.right - w), work.left), line = px(theme::rowHeight);
        LONG y = options.above ? anchor.y - h : anchor.y;
        if (y < work.top) y = anchor.y + line;             // 上に入らなければ、行の下へ
        if (y + h > work.bottom) y = anchor.y - line - h;  // 下に入らなければ、行の上へ
        y = std::max(std::min(y, work.bottom - h), work.top);
        setBounds({x, y, x + w, y + h});
        show(true);
        invalidate();
    }

    const HWND root;
    std::string text;
    TipOptions options;

protected:
    void paint(Canvas& c) override {
        const Rect area = client();
        c.fill(area, theme::popupBg);
        // 描く幅は、丸めで足りずに折り返しが変わらないよう少し広げる
        static_cast<TargetCanvas&>(c).strongParagraph(text, {padX, padY, area.w - 2 * padX + 1, area.h}, options.code ? theme::code : theme::text,
                                                      theme::text, font(), strong());
    }

private:
    static constexpr float padX = 10, padY = 6;
    Font font() const { return options.code ? Font::Code : Font::Ui; }
    StrongRange strong() const { return {options.strongStart, options.strongEnd}; }
};

std::unique_ptr<TipWindow> tipWindow;

}  // namespace

void showTip(HWND owner, POINT screenAnchor, const std::string& text, TipOptions options) {
    if (text.empty()) {
        hideTip();
        return;
    }
    const HWND root = GetAncestor(owner, GA_ROOT);
    if (!tipWindow || !tipWindow->hwnd() || tipWindow->root != root) tipWindow = std::make_unique<TipWindow>(root);
    tipWindow->open(screenAnchor, text, options);
}

void hideTip() {
    if (!tipWindow) return;
    tipWindow->text.clear();
    if (tipWindow->visible()) tipWindow->show(false);
}

std::string activeTip() { return tipWindow && tipWindow->hwnd() ? tipWindow->text : std::string(); }

}  // namespace ui
