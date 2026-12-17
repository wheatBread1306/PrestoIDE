// terminal_view.h の View の実装。子ウィンドウ、取り込み、キー、IME、選択
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>

#include <d2d1.h>
#include <imm.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>
#include <tuple>
#include <utility>

#include "core/back_buffer.h"
#include "core/text.h"
#include "terminal/pty.h"
#include "terminal/renderer.h"
#include "terminal/screen.h"
#include "terminal/terminal_view.h"

namespace terminal {
namespace {
using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;

constexpr wchar_t kClassName[] = L"CppEditorTerminal";
constexpr size_t kChunk = 16 * 1024;  // 解釈は 3〜4MB/s。1 回が 6ms の枠に収まる大きさ
constexpr std::chrono::milliseconds kDrainBudget{6};
constexpr UINT_PTR kDrainTimer = 1, kBlinkTimer = 2, kAutoScrollTimer = 3, kPaintTimer = 4;
constexpr std::chrono::milliseconds kFrame{15};  // 出力による描き直しの最短間隔

void appendUtf8(std::string& out, char32_t c) {
    if (c < 0x80) {
        out += static_cast<char>(c);
    } else if (c < 0x800) {
        out += static_cast<char>(0xC0 | (c >> 6));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        out += static_cast<char>(0xE0 | (c >> 12));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (c >> 18));
        out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    }
}

// 未確定文字の幅。確定した文字の幅は libvterm が決めるので、ここは見た目だけの近似でよい
int preeditWidth(char32_t c) {
    const bool wide = (c >= 0x1100 && c <= 0x115F) || (c >= 0x2E80 && c <= 0xA4CF) || (c >= 0xAC00 && c <= 0xD7A3) ||
                      (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFE30 && c <= 0xFE6F) || (c >= 0xFF01 && c <= 0xFF60) ||
                      (c >= 0xFFE0 && c <= 0xFFE6) || (c >= 0x1F300 && c <= 0x1FAFF) || (c >= 0x20000 && c <= 0x3FFFD);
    return wide ? 2 : 1;
}

bool held(int vk) { return (GetKeyState(vk) & 0x8000) != 0; }

// プログラムへ送らないキー (修飾キー単独、IME の切り替え、音量など)
bool isModifierOrSystemKey(UINT vk) {
    constexpr UINT kKeys[] = {VK_SHIFT,   VK_CONTROL, VK_MENU,    VK_LSHIFT,     VK_RSHIFT, VK_LCONTROL, VK_RCONTROL,
                              VK_LMENU,   VK_RMENU,   VK_LWIN,    VK_RWIN,       VK_APPS,   VK_CAPITAL,  VK_NUMLOCK,
                              VK_SCROLL,  VK_KANA,    VK_JUNJA,   VK_FINAL,      VK_KANJI,  VK_IME_ON,   VK_IME_OFF,
                              VK_CONVERT, VK_ACCEPT,  VK_NONCONVERT, VK_MODECHANGE};
    return std::find(std::begin(kKeys), std::end(kKeys), vk) != std::end(kKeys) ||
           (vk >= VK_BROWSER_BACK && vk <= VK_LAUNCH_APP2) || (vk >= 0xF0 && vk <= 0xFE);
}

// この WM_KEYDOWN から TranslateMessage が作った文字だけを捨てる (lParam が同じ)。後に並んだ別の入力は残す
void eatTranslatedChars(HWND h, LPARAM key) {
    MSG m;
    for (const auto& [first, last] : {std::pair<UINT, UINT>{WM_CHAR, WM_DEADCHAR}, std::pair<UINT, UINT>{WM_SYSCHAR, WM_SYSDEADCHAR}})
        while (PeekMessageW(&m, h, first, last, PM_NOREMOVE | PM_NOYIELD) && m.lParam == key)
            if (!PeekMessageW(&m, h, first, last, PM_REMOVE | PM_NOYIELD)) break;
}

// Ctrl と Alt を除いて、このキーが表す文字。キーボードの状態 (デッドキー) は変えない
char16_t plainChar(UINT vk, UINT scan) {
    BYTE state[256] = {};
    if (!GetKeyboardState(state)) return 0;
    for (const int k : {VK_CONTROL, VK_LCONTROL, VK_RCONTROL, VK_MENU, VK_LMENU, VK_RMENU}) state[k] = 0;
    wchar_t buf[8] = {};
    const int n = ToUnicodeEx(vk, scan, state, buf, 8, 4, GetKeyboardLayout(0));
    return n == 1 ? static_cast<char16_t>(buf[0]) : u'\0';
}

class Clipboard {
public:
    explicit Clipboard(HWND h) {
        for (int i = 0; i < 5 && !open_; ++i) {
            if (i) Sleep(10);
            open_ = OpenClipboard(h) != FALSE;
        }
    }
    ~Clipboard() {
        if (open_) CloseClipboard();
    }
    Clipboard(const Clipboard&) = delete;
    Clipboard& operator=(const Clipboard&) = delete;
    explicit operator bool() const { return open_; }

private:
    bool open_ = false;
};

bool copyToClipboard(HWND h, const std::string& utf8) {
    std::string crlf;
    for (const char c : utf8) {
        if (c == '\n') crlf += '\r';
        crlf += c;
    }
    const std::wstring w = core::toWide(crlf);
    const Clipboard clip(h);
    if (!clip) return false;
    const size_t bytes = (w.size() + 1) * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!mem) return false;
    if (void* p = GlobalLock(mem)) {
        memcpy(p, w.c_str(), bytes);
        GlobalUnlock(mem);
        EmptyClipboard();
        if (SetClipboardData(CF_UNICODETEXT, mem)) return true;  // 持ち主が移った
    }
    GlobalFree(mem);
    return false;
}

struct PasteData {
    PasteAction action = PasteAction::None;
    std::string text;
};

PasteData readPaste(HWND h, bool bracketedPaste) {
    static const UINT pngFormat = RegisterClipboardFormatW(L"PNG");
    const Clipboard clip(h);
    if (!clip) return {};
    const ClipboardFormats formats{
        IsClipboardFormatAvailable(CF_UNICODETEXT) != FALSE,
        IsClipboardFormatAvailable(CF_DIB) != FALSE || IsClipboardFormatAvailable(CF_DIBV5) != FALSE ||
            IsClipboardFormatAvailable(CF_BITMAP) != FALSE ||
            (pngFormat != 0 && IsClipboardFormatAvailable(pngFormat) != FALSE),
        IsClipboardFormatAvailable(CF_HDROP) != FALSE,
    };
    const PasteAction action = choosePasteAction(formats, bracketedPaste);
    if (action == PasteAction::Text) {
        HANDLE mem = GetClipboardData(CF_UNICODETEXT);
        if (!mem) return {};
        const auto* p = static_cast<const wchar_t*>(GlobalLock(mem));
        if (!p) return {};
        struct Unlock {
            HANDLE m;
            ~Unlock() { GlobalUnlock(m); }
        } unlock{mem};
        return {action, core::toUtf8({p, wcsnlen(p, GlobalSize(mem) / sizeof(wchar_t))})};
    }
    if (action == PasteAction::FilePaths) {
        const auto drop = static_cast<HDROP>(GetClipboardData(CF_HDROP));
        if (!drop) return {};
        const UINT count = DragQueryFileW(drop, 0xFFFFFFFFu, nullptr, 0);
        std::vector<std::string> paths;
        paths.reserve(count);
        for (UINT i = 0; i < count; ++i) {
            const UINT len = DragQueryFileW(drop, i, nullptr, 0);
            if (len == 0 || len == 0xFFFFFFFFu) continue;
            std::wstring w(len, L'\0');
            const UINT n = DragQueryFileW(drop, i, w.data(), len + 1);
            if (n > 0) {
                w.resize(n);
                paths.push_back(core::toUtf8(w));
            }
        }
        return {action, formatDropPaths(paths)};
    }
    return {action, {}};
}

// ネットワークの先は、確かめるだけで長く待たされるので調べない
bool isRemote(const std::filesystem::path& p) {
    const std::wstring root = p.root_name().wstring();
    if (root.size() != 2 || root[1] != L':') return true;
    return GetDriveTypeW((root + L"\\").c_str()) == DRIVE_REMOTE;
}

struct AbsPos {  // 捨てた行も数えた位置。履歴があふれてもずれない
    int64_t line = 0;
    int col = 0;
    auto operator<=>(const AbsPos&) const = default;
};

struct LinkHit {
    std::filesystem::path file;
    int line = 1, col = 1;
    std::string url;
    AbsPos from, to;
};

class ViewImpl final : public View {
public:
    ViewImpl(const Theme& theme, core::Post post, Events events)
        : post_(std::move(post)), events_(std::move(events)), renderer_(theme, USER_DEFAULT_SCREEN_DPI) {
        Screen::Hooks hooks;
        hooks.output = [this](std::string_view b) {
            if (pty_) pty_->write(b);
        };
        hooks.title = [this](std::string t) { pendingTitle_ = std::move(t); };
        screen_ = std::make_unique<Screen>(24, 80, std::move(hooks));
    }

    ~ViewImpl() override {
        alive_.reset();
        pty_.reset();
        if (hwnd_) {
            SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
            DestroyWindow(hwnd_);
        }
    }

    bool createWindow(HWND parent) {
        static const ATOM cls = [] {
            WNDCLASSEXW c{};
            c.cbSize = sizeof c;
            c.style = CS_DBLCLKS;
            c.lpfnWndProc = &ViewImpl::wndProc;
            c.hInstance = GetModuleHandleW(nullptr);
            c.lpszClassName = kClassName;
            return RegisterClassExW(&c);
        }();
        if (!cls) return false;
        CreateWindowExW(0, kClassName, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_TABSTOP, 0, 0, 0, 0, parent,
                        nullptr, GetModuleHandleW(nullptr), this);
        if (!hwnd_) return false;
        renderer_.setDpi(GetDpiForWindow(hwnd_));
        return true;
    }

    HWND hwnd() const override { return hwnd_; }
    bool running() const override { return pty_ != nullptr; }
    void kill() override {
        if (pty_) pty_->kill();
    }

    bool start(const project::LaunchSpec& spec, std::string* error) override {
        ++generation_;  // 前のセッションの知らせは、これ以後すべて捨てる
        pty_.reset();
        if (hwnd_) KillTimer(hwnd_, kDrainTimer);
        clearSelection();
        screen_->startSession();
        follow_ = true;
        invalidateAll();
        afterFeed();
        std::error_code ec;
        cwd_ = spec.cwd.empty() ? std::filesystem::current_path(ec) : spec.cwd;
        auto wake = [this, post = post_, alive = std::weak_ptr<int>(alive_), generation = generation_] {
            post([this, alive, generation] {
                if (alive.expired() || generation != generation_) return;
                try {
                    drain();
                } catch (...) {  // 知らせの処理から例外を漏らさない
                }
            });
        };
        pty_ = Pty::start(spec, screen_->cols(), screen_->rows(), std::move(wake), error);
        return pty_ != nullptr;
    }

    void sendText(std::string_view utf8) override { send(utf8); }

    void pasteText(std::string_view utf8) override {
        if (!pty_ || utf8.empty()) return;
        scrollToBottom();
        screen_->paste(utf8);
    }

    void print(std::string_view utf8) override {
        std::string s;
        s.reserve(utf8.size() + 16);
        for (size_t i = 0; i < utf8.size(); ++i) {
            if (utf8[i] == '\n' && (i == 0 || utf8[i - 1] != '\r')) s += '\r';
            s += utf8[i];
        }
        screen_->feed(s);
        afterFeed();
        deliver(false, false, 0);
    }

    void clear() override {
        screen_->clear();
        clearSelection();
        follow_ = true;
        invalidateAll();
        afterFeed();
    }

    std::string text() const override { return screen_->text(); }
    bool mouseReporting() const override { return reporting(); }

private:
    // ---- ウィンドウ ----
    static LRESULT CALLBACK wndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
        if (m == WM_NCCREATE) {
            auto* created = static_cast<ViewImpl*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
            created->hwnd_ = h;
            SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(created));
            return DefWindowProcW(h, m, w, l);
        }
        auto* self = reinterpret_cast<ViewImpl*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (!self) return DefWindowProcW(h, m, w, l);
        if (m == WM_NCDESTROY) {  // 親が先に消えたとき
            SetWindowLongPtrW(h, GWLP_USERDATA, 0);
            self->target_.Reset();
            self->hwnd_ = nullptr;
            return DefWindowProcW(h, m, w, l);
        }
        try {
            if (const auto r = self->handle(h, m, w, l)) return *r;
        } catch (...) {  // 1 つのメッセージの失敗で全体を落とさない。self はもう無いかもしれないので触らない
            return 0;
        }
        return DefWindowProcW(h, m, w, l);
    }

    // 処理しなければ nullopt (既定の処理へ)
    std::optional<LRESULT> handle(HWND h, UINT m, WPARAM w, LPARAM l) {
        switch (m) {
            case WM_PAINT: onPaint(); return 0;
            case WM_PRINTCLIENT: onPrint(reinterpret_cast<HDC>(w)); return 0;
            case WM_ERASEBKGND: return 1;
            case WM_SIZE: layout(); return 0;
            case WM_DPICHANGED_AFTERPARENT:
                renderer_.setDpi(GetDpiForWindow(h));
                layout();
                invalidateAll();
                updateImePosition();
                return 0;
            case WM_TIMER: return onTimer(w);
            case WM_GETDLGCODE: return DLGC_WANTALLKEYS;
            case WM_SETFOCUS: onFocus(true); return 0;
            case WM_KILLFOCUS: onFocus(false); return 0;

            case WM_KEYDOWN:
            case WM_SYSKEYDOWN: return onKeyDown(h, static_cast<UINT>(w), l);
            case WM_KEYUP:
            case WM_SYSKEYUP:
                if (w == VK_CONTROL) clearLink();
                if (w == VK_MENU || w == VK_F10) return 0;  // 既定の処理だと親のメニューに入ってしまう
                return std::nullopt;
            case WM_CHAR: onChar(static_cast<wchar_t>(w)); return 0;
            case WM_SYSCHAR:
                if (w == L' ') return std::nullopt;  // Alt+Space のシステムメニュー
                return 0;
            case WM_DEADCHAR:
            case WM_SYSDEADCHAR: return 0;

            case WM_IME_SETCONTEXT:
                return DefWindowProcW(h, m, w, l & ~static_cast<LPARAM>(static_cast<DWORD>(ISC_SHOWUICOMPOSITIONWINDOW)));
            case WM_IME_STARTCOMPOSITION:
                composing_ = true;
                updateImePosition();
                return 0;
            case WM_IME_COMPOSITION: onComposition(l); return 0;
            case WM_IME_ENDCOMPOSITION:
                composing_ = false;
                setPreedit({}, {}, 0);
                return 0;

            case WM_SETCURSOR:
                if (LOWORD(l) != HTCLIENT) return std::nullopt;
                SetCursor(LoadCursorW(nullptr, link_ ? IDC_HAND : reporting() ? IDC_ARROW : IDC_IBEAM));
                return TRUE;
            case WM_LBUTTONDOWN: onButtonDown(MouseButton::Left, w, l, false); return 0;
            case WM_LBUTTONDBLCLK: onButtonDown(MouseButton::Left, w, l, true); return 0;
            case WM_MBUTTONDOWN:
            case WM_MBUTTONDBLCLK: onButtonDown(MouseButton::Middle, w, l, false); return 0;
            case WM_RBUTTONDOWN:
            case WM_RBUTTONDBLCLK: onButtonDown(MouseButton::Right, w, l, false); return 0;
            case WM_LBUTTONUP: onButtonUp(MouseButton::Left, w, l); return 0;
            case WM_MBUTTONUP: onButtonUp(MouseButton::Middle, w, l); return 0;
            case WM_RBUTTONUP: onButtonUp(MouseButton::Right, w, l); return 0;
            case WM_CONTEXTMENU: return 0;
            case WM_MOUSEMOVE: onMouseMove(w, l); return 0;
            case WM_MOUSELEAVE:
                mouseInside_ = false;
                clearLink();
                return 0;
            case WM_CAPTURECHANGED:
                selecting_ = false;
                reported_.reset();
                KillTimer(h, kAutoScrollTimer);
                return 0;
            case WM_MOUSEWHEEL: onWheel(w, l); return 0;
            default: return std::nullopt;
        }
    }

    std::optional<LRESULT> onTimer(WPARAM id) {
        if (id == kDrainTimer) {
            KillTimer(hwnd_, kDrainTimer);
            drain();  // この後は自分が無いかもしれない
            return 0;
        }
        if (id == kPaintTimer) {
            releasePaint();
            return 0;
        }
        if (id == kBlinkTimer) {
            cursorOn_ = !cursorOn_;
            invalidateCursor();
            return 0;
        }
        if (id == kAutoScrollTimer) {
            if (selecting_) autoScroll();
            return 0;
        }
        return std::nullopt;
    }

    void layout() {
        RECT rc;
        if (!hwnd_ || !GetClientRect(hwnd_, &rc) || rc.right <= 0 || rc.bottom <= 0) return;
        invalidateAll();
        const int cols = std::max<int>(Screen::kMinCols, (rc.right - renderer_.padX() * 2) / renderer_.cellWidth());
        const int rows = std::max<int>(Screen::kMinRows, (rc.bottom - renderer_.padY() * 2) / renderer_.cellHeight());
        if (cols == screen_->cols() && rows == screen_->rows()) return;
        const bool reflow = cols != screen_->cols();
        const int fromBottom = screen_->historyLines() - top();
        if (reflow) clearSelection();
        screen_->resize(rows, cols);
        if (pty_) pty_->resize(screen_->cols(), screen_->rows());
        if (reflow && !follow_) topAbs_ = std::max(0, screen_->historyLines() - fromBottom) + screen_->droppedLines();
        afterFeed();
    }

    // ---- 取り込み ----
    void drain() {
        if (!pty_) return;
        const auto end = Clock::now() + kDrainBudget;
        bool more = true, ended = false, gotOutput = false;
        int exitCode = 0;
        while (more && !ended) {
            const Pty::Chunk c = pty_->take(kChunk);
            if (!c.bytes.empty()) {
                screen_->feed(c.bytes);
                gotOutput = true;
            }
            more = c.more, ended = c.ended, exitCode = c.exitCode;
            if (Clock::now() >= end) break;
        }
        if (ended) pty_.reset();
        // post で続けると、入力と描画より先に処理されて画面が固まる
        else if (more) SetTimer(hwnd_, kDrainTimer, 1, nullptr);
        // 1 行ずつ届く出力を、そのたびに描くと CPU を使い切る。直前に描いたばかりなら少し待ってまとめる
        {
            struct Hold {
                bool& on;
                ~Hold() { on = false; }
            } hold{holdPaint_};
            holdPaint_ = Clock::now() - lastPaint_ < kFrame;
            afterFeed();
        }
        if (!IsRectEmpty(&heldPaint_)) {
            if (Clock::now() - lastPaint_ < kFrame) SetTimer(hwnd_, kPaintTimer, static_cast<UINT>(kFrame.count()), nullptr);
            else releasePaint();
        }
        deliver(gotOutput, ended, exitCode);
    }

    // 溜めた知らせを渡す。呼んだ先で start() や破棄をされてもよいように、呼んだ後はメンバに触らない
    void deliver(bool gotOutput, bool ended, int exitCode) {
        const std::weak_ptr<int> alive = alive_;
        const unsigned generation = generation_;
        const auto onExit = events_.onExit;
        if (auto title = std::exchange(pendingTitle_, std::nullopt)) {
            if (const auto onTitle = events_.onTitle) onTitle(std::move(*title));
            if (alive.expired() || generation != generation_) return;
        }
        if (gotOutput) {
            if (const auto onOutput = events_.onOutput) onOutput();
            if (alive.expired() || generation != generation_) return;
        }
        if (ended && onExit) onExit(exitCode);
    }

    // 画面の中身が変わった後に呼ぶ。変わった行だけを描き直す
    void afterFeed() {
        const Screen::Dirty d = screen_->takeDirty();
        const bool changed = d.first < d.last;
        if (const bool alt = screen_->altScreen(); alt != wasAlt_) {
            wasAlt_ = alt;
            clearSelection();
        }
        if (!follow_) {
            if (topAbs_ < screen_->droppedLines()) topAbs_ = screen_->droppedLines(), invalidateAll();
            if (topAbs_ - screen_->droppedLines() >= screen_->historyLines()) {
                follow_ = true;
                invalidateAll();
            } else if (hwnd_ && changed) {  // 帯の長さが変わる
                RECT rc;
                GetClientRect(hwnd_, &rc);
                rc.left = rc.right - renderer_.scrollbarWidth();
                invalidate(rc);
            }
        }
        const int shift = screen_->historyLines() - top();
        if (changed) invalidateRows(d.first + shift, d.last + shift);
        const Cursor c = screen_->cursor();
        const bool moved = c.row != lastCursor_.row || c.col != lastCursor_.col || c.visible != lastCursor_.visible ||
                           c.shape != lastCursor_.shape || c.blink != lastCursor_.blink;
        if (moved) {
            invalidateRows(lastCursor_.row + shift, lastCursor_.row + shift + 1);
            invalidateRows(c.row + shift, c.row + shift + 1);
            lastCursor_ = c;
            restartBlink();
        }
        if ((moved || changed) && composing_) {
            placePreedit();
            updateImePosition();
        }
        if (hasSelection() && (selFrom_.line < screen_->droppedLines() || selectionTail() != selTail_)) clearSelection();
        if (changed) clearLink();
    }

    // ---- 描画 ----
    int top() const { return follow_ ? screen_->historyLines() : static_cast<int>(topAbs_ - screen_->droppedLines()); }

    Frame frame() const {
        Frame f;
        f.screen = screen_.get();
        f.top = top();
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        f.client = {rc.right, rc.bottom};
        f.focused = focused_;
        f.cursorOn = cursorOn_;
        if (hasSelection()) f.selectionFrom = relative(selFrom_), f.selectionTo = relative(selTo_);
        if (link_) f.linkFrom = relative(link_->from), f.linkTo = relative(link_->to);
        f.preedit = &preedit_;
        f.preeditCaret = preeditCaret_;
        return f;
    }

    ID2D1Factory* factory() {
        if (!factory_) D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory_.GetAddressOf());
        return factory_.Get();
    }

    static D2D1_RENDER_TARGET_PROPERTIES targetProperties() {
        // DPI は 96 に固定してピクセルで描く。GPU はメモリを 50MB 以上使うので使わない
        return D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                                            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96, 96);
    }

    void onPaint() {
        PAINTSTRUCT ps;
        BeginPaint(hwnd_, &ps);
        struct End {
            HWND h;
            PAINTSTRUCT* p;
            ~End() { EndPaint(h, p); }
        } end{hwnd_, &ps};
        lastPaint_ = Clock::now();
        const Frame f = frame();
        if (f.client.cx <= 0 || f.client.cy <= 0 || !factory()) return;
        // ウィンドウへ直接描かない理由は core/back_buffer.h。写すのは描き直す範囲だけなので、その外の絵は変わらない
        if (!target_) {
            const auto props = targetProperties();
            if (FAILED(factory_->CreateDCRenderTarget(&props, &target_))) return;
        }
        const RECT whole{0, 0, f.client.cx, f.client.cy};
        const HDC memory = buffer_.prepare(f.client.cx, f.client.cy);
        if (!memory) return;
        if (FAILED(target_->BindDC(memory, &whole))) {
            target_.Reset();
            return;
        }
        target_->BeginDraw();
        try {
            renderer_.paint(*target_.Get(), f, ps.rcPaint);
        } catch (...) {
            target_.Reset();  // 描きかけなので作り直す
            throw;
        }
        if (FAILED(target_->EndDraw())) {  // D2DERR_RECREATE_TARGET など
            target_.Reset();
            invalidateAll();
            return;
        }
        const RECT& r = ps.rcPaint;
        BitBlt(ps.hdc, r.left, r.top, r.right - r.left, r.bottom - r.top, memory, r.left, r.top, SRCCOPY);
    }

    // 渡された HDC に描く。見えないウィンドウの撮影とテストはこの経路
    void onPrint(HDC dc) {
        const Frame f = frame();
        if (!dc || f.client.cx <= 0 || f.client.cy <= 0 || !factory()) return;
        ComPtr<ID2D1DCRenderTarget> rt;
        const auto props = targetProperties();
        if (FAILED(factory_->CreateDCRenderTarget(&props, &rt))) return;
        const RECT rc{0, 0, f.client.cx, f.client.cy};
        if (FAILED(rt->BindDC(dc, &rc))) return;
        rt->BeginDraw();
        renderer_.paint(*rt.Get(), f, rc);
        rt->EndDraw();
    }

    void invalidate(const RECT& rc) {
        if (holdPaint_) UnionRect(&heldPaint_, &heldPaint_, &rc);
        else InvalidateRect(hwnd_, &rc, FALSE);
    }
    void releasePaint() {
        KillTimer(hwnd_, kPaintTimer);
        if (!IsRectEmpty(&heldPaint_)) InvalidateRect(hwnd_, &heldPaint_, FALSE);
        heldPaint_ = {};
    }
    void invalidateAll() {
        RECT rc;
        if (hwnd_ && GetClientRect(hwnd_, &rc)) invalidate(rc);
    }
    void invalidateRows(int first, int last) {  // 見えている行の番号
        if (!hwnd_) return;
        first = std::max(first, 0), last = std::min(last, screen_->rows());
        if (first >= last) return;
        RECT rc;
        GetClientRect(hwnd_, &rc);
        rc.top = renderer_.padY() + first * renderer_.cellHeight();
        rc.bottom = renderer_.padY() + last * renderer_.cellHeight();
        invalidate(rc);
    }
    void invalidateCursor() {
        if (!preedit_.empty()) return invalidateAll();
        const int row = screen_->cursor().row + screen_->historyLines() - top();
        invalidateRows(row, row + 1);
    }

    void restartBlink() {
        cursorOn_ = true;
        if (!hwnd_) return;
        const UINT ms = GetCaretBlinkTime();
        const Cursor c = screen_->cursor();
        if (focused_ && ms != 0 && ms != INFINITE && ((c.visible && c.blink) || !preedit_.empty()))
            SetTimer(hwnd_, kBlinkTimer, ms, nullptr);
        else KillTimer(hwnd_, kBlinkTimer);
    }

    void onFocus(bool in) {
        focused_ = in;
        if (pty_) screen_->focus(in);
        restartBlink();
        invalidateCursor();
    }

    // ---- スクロール ----
    void scrollTo(int line) {
        line = std::clamp(line, 0, screen_->historyLines());
        if (line == top()) return;
        follow_ = line == screen_->historyLines();
        topAbs_ = line + screen_->droppedLines();
        clearLink();
        invalidateAll();
        updateImePosition();
    }
    void scrollBy(int lines) { scrollTo(top() + lines); }
    void scrollToBottom() { scrollTo(screen_->historyLines()); }

    // ---- キー ----
    void send(std::string_view bytes) {
        if (!pty_ || bytes.empty()) return;
        scrollToBottom();
        pty_->write(bytes);
        restartBlink();
        invalidateCursor();
    }

    std::optional<LRESULT> onKeyDown(HWND h, UINT vk, LPARAM l) {
        if (vk == VK_PROCESSKEY) return std::nullopt;
        const bool ctrl = held(VK_CONTROL), shift = held(VK_SHIFT), alt = held(VK_MENU);
        const std::weak_ptr<int> alive = alive_;
        if (const auto filter = events_.filterKey; filter && filter(vk, ctrl, shift, alt)) {
            if (IsWindow(h)) eatTranslatedChars(h, l);
            return 0;
        }
        if (alive.expired()) return 0;
        if (alt && (vk == VK_F4 || vk == VK_SPACE)) return std::nullopt;
        if (vk == VK_MENU) return 0;
        if (vk == VK_CONTROL) {
            if (mouseInside_ && !selecting_ && !shift) updateLink(true);
            return 0;
        }
        if (isModifierOrSystemKey(vk)) return std::nullopt;
        if (ownKey(vk, ctrl, shift, alt)) {
            eatTranslatedChars(h, l);
            return 0;
        }

        const bool control = vk == VK_RETURN || vk == VK_TAB || vk == VK_BACK || vk == VK_ESCAPE;
        const bool isChar = vk == VK_PACKET || MapVirtualKeyW(vk, MAPVK_VK_TO_CHAR) != 0;
        if (isChar && !control && ctrl == alt) return 0;  // WM_CHAR で届く

        const UINT scan = (static_cast<UINT>(l) >> 16) & 0xFF;
        char16_t unicode = 0;
        if (vk == VK_RETURN) unicode = 0x0D;
        else if (vk == VK_TAB) unicode = 0x09;
        else if (vk == VK_BACK) unicode = ctrl ? 0x7F : 0x08;
        else if (vk == VK_ESCAPE) unicode = 0x1B;
        else if (ctrl && !alt && vk >= 'A' && vk <= 'Z') unicode = static_cast<char16_t>(vk - 'A' + 1);
        else if (alt && !ctrl && isChar) unicode = plainChar(vk, scan);
        const unsigned state = (shift ? SHIFT_PRESSED : 0u) | (ctrl ? LEFT_CTRL_PRESSED : 0u) |
                               (alt ? LEFT_ALT_PRESSED : 0u) | ((l & (1 << 24)) ? ENHANCED_KEY : 0u);
        eatTranslatedChars(h, l);
        send(encodeTerminalKey(vk, scan, unicode, state, screen_->bracketedPaste()));
        return 0;
    }

    // ターミナル自身の操作。処理したら true
    bool ownKey(UINT vk, bool ctrl, bool shift, bool alt) {
        if (alt) return false;
        if (ctrl && vk == 'C' && (shift || hasSelection())) {
            copySelection();
            return true;
        }
        if ((ctrl && vk == 'V') || (shift && !ctrl && vk == VK_INSERT)) {
            paste();
            return true;
        }
        if (shift && !ctrl && (vk == VK_PRIOR || vk == VK_NEXT) && !screen_->altScreen()) {
            scrollBy(vk == VK_PRIOR ? -screen_->rows() : screen_->rows());
            return true;
        }
        return false;
    }

    void onChar(wchar_t c) {
        if (IS_HIGH_SURROGATE(c)) {
            highSurrogate_ = c;
            return;
        }
        const wchar_t high = std::exchange(highSurrogate_, L'\0');
        std::wstring s;
        if (IS_LOW_SURROGATE(c)) {
            if (!high) return;
            s += high;
        } else if (c < 0x20 || c == 0x7F) {
            return;
        }
        s += c;
        send(core::toUtf8(s));
    }

    void paste() {
        if (!pty_) return;
        const PasteData data = readPaste(hwnd_, screen_->bracketedPaste());
        if (data.action == PasteAction::ImageKey) {
            send(encodeKey('V', MapVirtualKeyW('V', MAPVK_VK_TO_VSC), u'v', LEFT_ALT_PRESSED));
            return;
        }
        if (data.text.empty()) return;
        scrollToBottom();
        screen_->paste(data.text);
    }

    void copySelection() {
        if (!hasSelection()) return;
        // 他のアプリがクリップボードを使っていて書けなければ、選択を残してやり直せるようにする
        if (copyToClipboard(hwnd_, screen_->text(relative(selFrom_), relative(selTo_)))) clearSelection();
    }

    // ---- IME ----
    void onComposition(LPARAM l) {
        HIMC imc = ImmGetContext(hwnd_);
        if (!imc) return;
        struct Release {
            HWND h;
            HIMC c;
            ~Release() { ImmReleaseContext(h, c); }
        } release{hwnd_, imc};
        auto read = [&](DWORD what) {
            std::wstring s;
            const LONG bytes = ImmGetCompositionStringW(imc, what, nullptr, 0);
            if (bytes > 0) {
                s.resize(static_cast<size_t>(bytes) / sizeof(wchar_t));
                ImmGetCompositionStringW(imc, what, s.data(), static_cast<DWORD>(bytes));
            }
            return s;
        };
        if (l & GCS_RESULTSTR) {
            setPreedit({}, {}, 0);
            send(core::toUtf8(read(GCS_RESULTSTR)));
        }
        if (l & GCS_COMPSTR) {
            std::vector<BYTE> attr;
            if (const LONG n = ImmGetCompositionStringW(imc, GCS_COMPATTR, nullptr, 0); n > 0) {
                attr.resize(static_cast<size_t>(n));
                ImmGetCompositionStringW(imc, GCS_COMPATTR, attr.data(), static_cast<DWORD>(n));
            }
            const LONG caret = ImmGetCompositionStringW(imc, GCS_CURSORPOS, nullptr, 0);
            scrollToBottom();
            setPreedit(read(GCS_COMPSTR), std::move(attr), caret < 0 ? 0 : static_cast<int>(caret & 0xFFFF));
            updateImePosition();
        } else if (l == 0) {
            setPreedit({}, {}, 0);
        }
    }

    void setPreedit(std::wstring text, std::vector<BYTE> attr, int caret) {
        if (text.empty() && preeditText_.empty()) return;
        preeditText_ = std::move(text);
        preeditAttr_ = std::move(attr);
        preeditCaretIndex_ = static_cast<size_t>(caret);
        placePreedit();
        restartBlink();
    }

    // 未確定文字をカーソルの位置から並べる。右端で折り返し、下にはみ出す分は全体を上へずらす
    void placePreedit() {
        preedit_.clear();
        const Cursor cur = screen_->cursor();
        const int cols = screen_->cols();
        int row = cur.row, col = std::min(cur.col, cols - 1);
        TextPos caret{row, col};
        for (size_t i = 0; i < preeditText_.size();) {
            const bool pair = IS_HIGH_SURROGATE(preeditText_[i]) && i + 1 < preeditText_.size();
            char32_t c = preeditText_[i];
            if (pair) c = 0x10000 + ((c - 0xD800) << 10) + (static_cast<char32_t>(preeditText_[i + 1]) - 0xDC00);
            const size_t n = pair ? 2 : 1;
            const int width = preeditWidth(c);
            if (col + width > cols) ++row, col = 0;
            if (i <= preeditCaretIndex_) caret = {row, col};
            const BYTE a = i < preeditAttr_.size() ? preeditAttr_[i] : static_cast<BYTE>(ATTR_INPUT);
            preedit_.push_back({preeditText_.substr(i, n), {row, col}, width,
                                a == ATTR_TARGET_CONVERTED || a == ATTR_TARGET_NOTCONVERTED});
            col += width;
            i += n;
        }
        if (!preedit_.empty() && preeditCaretIndex_ >= preeditText_.size()) {
            if (col >= cols) ++row, col = 0;
            caret = {row, col};
        }
        const int shift = screen_->historyLines() - std::max(0, row - (screen_->rows() - 1));
        for (PreeditGlyph& g : preedit_) g.pos.line += shift;
        preeditCaret_ = {caret.line + shift, caret.col};
        invalidateAll();
    }

    void updateImePosition() {
        if (!composing_ || !hwnd_) return;
        HIMC imc = ImmGetContext(hwnd_);
        if (!imc) return;
        const Cursor cur = screen_->cursor();
        TextPos at{screen_->historyLines() + cur.row, cur.col};
        if (!preedit_.empty()) {  // 変換対象の文節の頭。なければ先頭
            const auto it = std::find_if(preedit_.begin(), preedit_.end(), [](const PreeditGlyph& g) { return g.target; });
            at = (it != preedit_.end() ? *it : preedit_.front()).pos;
        }
        const int x = renderer_.padX() + at.col * renderer_.cellWidth();
        const int y = renderer_.padY() + (at.line - top()) * renderer_.cellHeight();
        COMPOSITIONFORM comp{};
        comp.dwStyle = CFS_POINT;
        comp.ptCurrentPos = {x, y};
        ImmSetCompositionWindow(imc, &comp);
        CANDIDATEFORM cand{};
        cand.dwStyle = CFS_EXCLUDE;
        cand.ptCurrentPos = {x, y};
        cand.rcArea = {x, y, x + renderer_.cellWidth(), y + renderer_.cellHeight()};
        ImmSetCandidateWindow(imc, &cand);
        ImmReleaseContext(hwnd_, imc);
    }

    // ---- 選択 ----
    TextPos relative(AbsPos p) const { return {static_cast<int>(p.line - screen_->droppedLines()), p.col}; }
    AbsPos absolute(TextPos p) const { return {p.line + screen_->droppedLines(), p.col}; }
    bool hasSelection() const { return selFrom_ != selTo_; }

    // 選択のうち、まだ書き換わりうる部分 (選択したときに画面の中だった行)
    std::string selectionTail() const {
        const AbsPos from = std::max(selFrom_, AbsPos{selScreenTop_, 0});
        return from < selTo_ ? screen_->text(relative(from), relative(selTo_)) : std::string();
    }
    void select(AbsPos from, AbsPos to) {
        if (from == selFrom_ && to == selTo_) return;
        selFrom_ = from, selTo_ = to;
        selScreenTop_ = screen_->historyLines() + screen_->droppedLines();
        selTail_ = selectionTail();
        invalidateAll();
    }
    void clearSelection() {
        selecting_ = false;
        if (!hasSelection()) return;
        selFrom_ = selTo_ = {};
        selTail_.clear();
        invalidateAll();
    }

    TextPos cellAt(POINT p) const {  // 画面の外は端に丸める
        const int row = std::clamp((static_cast<int>(p.y) - renderer_.padY()) / renderer_.cellHeight(), 0, screen_->rows() - 1);
        const int col = std::clamp((static_cast<int>(p.x) - renderer_.padX()) / renderer_.cellWidth(), 0, screen_->cols() - 1);
        return {std::min(top() + row, screen_->lineCount() - 1), col};
    }
    TextPos boundaryAt(POINT p) const {  // 文字と文字の間。全角の途中にはしない
        const TextPos t = cellAt(p);
        const int half = renderer_.cellWidth() / 2, cols = screen_->cols();
        int col = std::clamp((static_cast<int>(p.x) - renderer_.padX() + half) / renderer_.cellWidth(), 0, cols);
        std::vector<Cell> cells;
        screen_->readLine(t.line, cells);
        const int step = col > t.col ? -1 : 1;  // 全角の左半分にいれば左の端、右半分なら右の端
        while (col > 0 && col < cols && cells[static_cast<size_t>(col)].width == 0) col += step;
        return {t.line, col};
    }

    std::pair<AbsPos, AbsPos> unitAt(POINT p) const {  // 選択の単位 (文字、単語、論理行)
        if (unit_ == 1) {
            const AbsPos b = absolute(boundaryAt(p));
            return {b, b};
        }
        const TextPos c = cellAt(p);
        if (unit_ == 2) return {absolute(screen_->wordStart(c)), absolute(screen_->wordEnd(c))};
        int first = c.line, last = c.line;
        while (first > 0 && screen_->wrapped(first - 1)) --first;
        while (last + 1 < screen_->lineCount() && screen_->wrapped(last)) ++last;
        return {absolute({first, 0}), absolute({last, screen_->cols()})};
    }
    void extendSelection(POINT p) {
        const auto [from, to] = unitAt(p);
        select(std::min(from, anchorFrom_), std::max(to, anchorTo_));
    }
    void autoScroll() {
        RECT rc;
        GetClientRect(hwnd_, &rc);
        const int ch = renderer_.cellHeight(), y = static_cast<int>(lastMouse_.y), bottom = static_cast<int>(rc.bottom);
        if (y < 0) scrollBy(-1 + y / ch);
        else if (y >= bottom) scrollBy(1 + (y - bottom) / ch);
        else return;
        extendSelection(lastMouse_);
    }

    // ---- マウス ----
    bool reporting() const { return pty_ && screen_->mouseMode() != MouseMode::None; }
    TextPos screenCell(POINT p) const {  // プログラムから見た行と桁
        const TextPos t = cellAt(p);
        return {std::clamp(t.line - screen_->historyLines(), 0, screen_->rows() - 1), t.col};
    }
    void report(MouseButton b, bool pressed, POINT p, bool shift, bool ctrl) {
        lastReported_ = screenCell(p);
        screen_->mouse(b, pressed, lastReported_.line, lastReported_.col, shift, ctrl, held(VK_MENU));
    }

    void onButtonDown(MouseButton b, WPARAM w, LPARAM l, bool doubleClick) {
        const POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        const bool shift = (w & MK_SHIFT) != 0, ctrl = (w & MK_CONTROL) != 0;
        if (GetFocus() != hwnd_ && IsWindowVisible(hwnd_)) {
            const std::weak_ptr<int> alive = alive_;
            SetFocus(hwnd_);  // 親がフォーカスの移動で何をするか分からない
            if (alive.expired()) return;
        }
        lastMouse_ = p;
        // Ctrl+クリックのリンクは、マウスを使うプログラム (Claude Code など) の中でも先に見る。リンクでなければ従来どおり送る
        if (b == MouseButton::Left && ctrl && !shift) {
            if (const auto hit = linkAt(cellAt(p))) {
                if (!hit->url.empty()) {
                    if (const auto open = events_.onOpenUrl) open(hit->url);
                } else if (const auto open = events_.onOpenFile) {
                    open(hit->file, hit->line, hit->col);
                }
                return;  // 自分が無いかもしれない
            }
        }
        if (reporting() && !shift) {
            clearSelection();
            SetCapture(hwnd_);
            reported_ = b;
            report(b, true, p, shift, ctrl);
            return;
        }
        if (b == MouseButton::Right) {
            if (hasSelection()) copySelection();
            else paste();
            return;
        }
        if (b != MouseButton::Left) return;
        const DWORD now = GetTickCount();
        const bool third = !doubleClick && unit_ == 2 && now - lastDouble_ <= GetDoubleClickTime() &&
                           std::abs(p.x - doubleAt_.x) <= GetSystemMetrics(SM_CXDOUBLECLK) &&
                           std::abs(p.y - doubleAt_.y) <= GetSystemMetrics(SM_CYDOUBLECLK);
        unit_ = doubleClick ? 2 : third ? 3 : 1;
        if (doubleClick) lastDouble_ = now, doubleAt_ = p;
        clearSelection();
        std::tie(anchorFrom_, anchorTo_) = unitAt(p);
        SetCapture(hwnd_);
        selecting_ = true;
        select(anchorFrom_, anchorTo_);
    }

    void onButtonUp(MouseButton b, WPARAM w, LPARAM l) {
        const POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        if (reported_ == b) {
            reported_.reset();
            if (reporting()) report(b, false, p, (w & MK_SHIFT) != 0, (w & MK_CONTROL) != 0);
            ReleaseCapture();
        } else if (selecting_ && b == MouseButton::Left) {
            extendSelection(p);
            selecting_ = false;
            ReleaseCapture();
        }
    }

    void onMouseMove(WPARAM w, LPARAM l) {
        const POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        lastMouse_ = p;
        const bool shift = (w & MK_SHIFT) != 0, ctrl = (w & MK_CONTROL) != 0;
        if (!mouseInside_) {
            TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, hwnd_, 0};
            mouseInside_ = TrackMouseEvent(&t) != FALSE;
        }
        if (selecting_) {
            RECT rc;
            GetClientRect(hwnd_, &rc);
            if (p.y < 0 || p.y >= rc.bottom) SetTimer(hwnd_, kAutoScrollTimer, 50, nullptr);
            else KillTimer(hwnd_, kAutoScrollTimer);
            extendSelection(p);
            return;
        }
        if (reporting() && !shift) {
            if (ctrl) updateLink(true);
            else clearLink();
            const MouseMode mode = screen_->mouseMode();
            if (mode != MouseMode::Move && !(mode == MouseMode::Drag && reported_)) return;
            if (const TextPos t = screenCell(p); t != lastReported_) {
                lastReported_ = t;
                screen_->mouseMove(t.line, t.col, shift, ctrl, held(VK_MENU));
            }
            return;
        }
        updateLink(ctrl);
    }

    void onWheel(WPARAM w, LPARAM l) {
        wheel_ += GET_WHEEL_DELTA_WPARAM(w);
        const bool shift = (GET_KEYSTATE_WPARAM(w) & MK_SHIFT) != 0, ctrl = (GET_KEYSTATE_WPARAM(w) & MK_CONTROL) != 0;
        const bool toProgram = reporting() && !shift;
        if (!toProgram && !screen_->altScreen()) {
            UINT lines = 3;
            SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
            const int perNotch = lines == WHEEL_PAGESCROLL ? screen_->rows() : static_cast<int>(std::min(lines, 100u));
            if (perNotch == 0) {
                wheel_ = 0;
                return;
            }
            const int n = wheel_ * perNotch / WHEEL_DELTA;  // 細かいホイールは 1 行ずつ動かす
            wheel_ -= n * WHEEL_DELTA / perNotch;
            scrollBy(-n);
            return;
        }
        const int notches = wheel_ / WHEEL_DELTA;
        wheel_ -= notches * WHEEL_DELTA;
        POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        ScreenToClient(hwnd_, &p);
        for (int i = 0; i < std::abs(notches); ++i) {
            if (toProgram) {
                report(notches > 0 ? MouseButton::WheelUp : MouseButton::WheelDown, true, p, shift, ctrl);
            } else {
                const UINT vk = notches > 0 ? VK_UP : VK_DOWN;
                const std::string key = encodeKey(vk, MapVirtualKeyW(vk, MAPVK_VK_TO_VSC), 0, ENHANCED_KEY);
                for (int k = 0; k < 3; ++k) send(key);
            }
        }
    }

    // ---- ファイルへのリンク ----
    std::optional<LinkHit> linkAt(TextPos p) const {
        constexpr int kMaxRows = 100;  // 折り返しが続く巨大な行で時間を使わない
        int first = p.line, last = p.line;
        while (first > 0 && p.line - first < kMaxRows && screen_->wrapped(first - 1)) --first;
        while (last + 1 < screen_->lineCount() && last - p.line < kMaxRows && screen_->wrapped(last)) ++last;
        std::string text;
        std::vector<std::pair<size_t, TextPos>> starts;  // 各セルの先頭バイト
        std::vector<Cell> cells;
        size_t at = 0;
        for (int line = first; line <= last; ++line) {
            screen_->readLine(line, cells);
            for (int c = 0; c < static_cast<int>(cells.size()); ++c) {
                const Cell& cell = cells[static_cast<size_t>(c)];
                if (cell.width != 0) {
                    starts.push_back({text.size(), {line, c}});
                    if (cell.chars[0] == 0) text += ' ';
                    for (const char32_t ch : cell.chars) {
                        if (ch == 0) break;
                        appendUtf8(text, ch);
                    }
                }
                if (TextPos{line, c} == p && !starts.empty()) at = starts.back().first;
            }
        }
        if (events_.onOpenUrl) {
            if (const auto foundUrl = findUrlLink(text, at)) {
                LinkHit hit{{}, 1, 1, foundUrl->url, absolute({first, 0}), absolute({last, screen_->cols()})};
                for (const auto& [byte, pos] : starts) {
                    if (byte == foundUrl->begin) hit.from = absolute(pos);
                    if (byte == foundUrl->end) {
                        hit.to = absolute(pos);
                        break;
                    }
                }
                return hit;
            }
        }
        // 行番号つきを先に探し、無いかファイルが無ければ、行番号のないパスとして探す
        const auto existing = [&](const std::optional<FileLink>& link) -> std::optional<std::filesystem::path> {
            if (!link) return std::nullopt;
            std::filesystem::path file = core::pathFromUtf8(link->path);
            if (!file.is_absolute()) file = cwd_ / file;
            file = file.lexically_normal();
            std::error_code ec;
            if (isRemote(file) || !std::filesystem::is_regular_file(file, ec)) return std::nullopt;
            return file;
        };
        auto found = findFileLink(text, at);
        auto file = existing(found);
        for (const bool asciiOnly : {false, true}) {
            if (file) break;
            found = findBarePath(text, at, asciiOnly);
            file = existing(found);
        }
        if (!file) return std::nullopt;
        LinkHit hit{std::move(*file), found->line, found->col, {}, absolute({first, 0}), absolute({last, screen_->cols()})};
        for (const auto& [byte, pos] : starts) {
            if (byte == found->begin) hit.from = absolute(pos);
            if (byte == found->end) {
                hit.to = absolute(pos);
                break;
            }
        }
        return hit;
    }
    void updateLink(bool ctrl) {
        if (!ctrl) {
            clearLink();
            return;
        }
        const TextPos cell = cellAt(lastMouse_);
        if (linkChecked_ == absolute(cell)) return;
        const bool had = link_.has_value();
        link_ = linkAt(cell);
        linkChecked_ = absolute(cell);
        if (had || link_) invalidateAll();
        if (had != link_.has_value()) SetCursor(LoadCursorW(nullptr, link_ ? IDC_HAND : reporting() ? IDC_ARROW : IDC_IBEAM));
    }
    void clearLink() {
        linkChecked_.reset();
        if (!link_) return;
        link_.reset();
        if (mouseInside_) SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
        invalidateAll();
    }

    HWND hwnd_ = nullptr;
    core::Post post_;
    Events events_;
    std::shared_ptr<int> alive_ = std::make_shared<int>(0);
    unsigned generation_ = 0;

    Renderer renderer_;
    ComPtr<ID2D1Factory> factory_;
    ComPtr<ID2D1DCRenderTarget> target_;
    core::BackBuffer buffer_;
    bool holdPaint_ = false;  // invalidate() を heldPaint_ に溜める
    RECT heldPaint_{};
    Clock::time_point lastPaint_{};
    std::unique_ptr<Screen> screen_;
    std::unique_ptr<Pty> pty_;
    std::filesystem::path cwd_;  // リンクの相対パスの基準。終わった後も使う
    std::optional<std::string> pendingTitle_;

    bool follow_ = true;  // 一番下に追従しているか。false なら topAbs_ を保つ
    int64_t topAbs_ = 0;
    bool wasAlt_ = false;
    Cursor lastCursor_;
    bool focused_ = false, cursorOn_ = true;

    wchar_t highSurrogate_ = 0;
    bool composing_ = false;
    std::wstring preeditText_;
    std::vector<BYTE> preeditAttr_;
    size_t preeditCaretIndex_ = 0;
    std::vector<PreeditGlyph> preedit_;
    TextPos preeditCaret_;

    AbsPos selFrom_, selTo_, anchorFrom_, anchorTo_;
    int64_t selScreenTop_ = 0;
    std::string selTail_;
    bool selecting_ = false;
    int unit_ = 1;  // 1 文字、2 単語、3 論理行
    DWORD lastDouble_ = 0;
    POINT doubleAt_{}, lastMouse_{};

    std::optional<MouseButton> reported_;  // プログラムに「押した」と伝えたボタン
    TextPos lastReported_{-1, -1};
    int wheel_ = 0;
    bool mouseInside_ = false;
    std::optional<LinkHit> link_;
    std::optional<AbsPos> linkChecked_;
};

}  // namespace

std::unique_ptr<View> View::create(HWND parent, const Theme& theme, core::Post post, Events events) {
    try {
        auto v = std::make_unique<ViewImpl>(theme, std::move(post), std::move(events));
        if (!v->createWindow(parent)) return nullptr;
        return v;
    } catch (...) {  // フォントや DirectWrite が使えない
        return nullptr;
    }
}

}  // namespace terminal
