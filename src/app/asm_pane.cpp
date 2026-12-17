// アセンブリの画面: 見出し 1 行 + 読み取り専用の Scintilla
#include <windows.h>

#include <commctrl.h>
#include <windowsx.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <stdexcept>

#include "app/asm_pane.h"
#include "core/i18n.h"
#include "editor/sci.h"
#include "ui/controls.h"

#pragma warning(push, 0)
#include "SciLexer.h"
#include "Scintilla.h"
#pragma warning(pop)

namespace app {

namespace theme = ui::theme;
using editor::sci;

namespace {

// マーカーの番号。大きい方が上に塗られるので、current > active > tint になる
constexpr int kTint = 0, kActive = 8, kCurrent = 9, kArrow = 10;
constexpr int kHeading = STYLE_LASTPREDEFINED + 1;  // 関数の見出し
constexpr UINT_PTR kSubclass = 2;

ui::Color fade(ui::Color c) {  // 地の色へ半分寄せる
    const auto mix = [&](int shift) { return (((c.rgb >> shift) & 255) + ((theme::editorBg.rgb >> shift) & 255)) / 2 << shift; };
    return {mix(16) | mix(8) | mix(0)};
}
ui::Color fromRef(LRESULT c) {
    const auto v = static_cast<uint32_t>(c);
    return {(v & 255) << 16 | (v & 0xFF00) | (v >> 16 & 255)};
}
bool isInput(UINT m) {
    switch (m) {
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_MOUSEMOVE:
        case WM_MOUSEWHEEL:
        case WM_VSCROLL:
        case WM_TIMER:  // ウィンドウの外へドラッグしている間のスクロール
            return true;
        default: return false;
    }
}
std::string hex(uint64_t v) {
    char text[17] = "";
    const auto end = std::to_chars(text, text + 16, v, 16).ptr;
    std::transform(text, end, text, [](char c) { return c >= 'a' ? static_cast<char>(c - 32) : c; });
    return {text, end};
}

class AsmPaneImpl : public AsmPane {
public:
    explicit AsmPaneImpl(HWND parent) : AsmPane(parent) {
        sci_ = editor::createSci(hwnd());
        if (!sci_) throw std::runtime_error(core::tr("Scintilla のウィンドウを作れません"));
        editor::applyLanguage(sci_, editor::Language::Asm);
        sci(sci_, SCI_STYLESETFORE, kHeading, theme::function.ref());
        sci(sci_, SCI_STYLESETBOLD, kHeading, 1);
        sci(sci_, SCI_STYLESETBACK, STYLE_LINENUMBER, theme::editorBg.ref());  // STYLECLEARALL が明るい色に戻している
        for (int s = 0; s <= kHeading; ++s) styles_[static_cast<size_t>(s)] = fromRef(sci(sci_, SCI_STYLEGETFORE, static_cast<WPARAM>(s)));
        sci(sci_, SCI_SETMODEVENTMASK, 0);
        sci(sci_, SCI_SETUNDOCOLLECTION, 0);
        sci(sci_, SCI_SETREADONLY, 1);
        sci(sci_, SCI_SETWRAPMODE, SC_WRAP_NONE);
        for (WPARAM m = 0; m < 5; ++m) sci(sci_, SCI_SETMARGINMASKN, m, 0);
        sci(sci_, SCI_SETMARGINTYPEN, 0, SC_MARGIN_COLOUR);
        sci(sci_, SCI_SETMARGINBACKN, 0, theme::editorBg.ref());
        sci(sci_, SCI_SETMARGINMASKN, 0, 1 << kArrow);
        sci(sci_, SCI_SETMARGINTYPEN, 1, SC_MARGIN_TEXT);
        sci(sci_, SCI_MARKERDEFINE, kArrow, SC_MARK_SHORTARROW);
        sci(sci_, SCI_MARKERSETFORE, kArrow, theme::warning.ref());
        sci(sci_, SCI_MARKERSETBACK, kArrow, theme::warning.ref());
        // カーソル行は枠だけにする。塗ると、その行の対応の色が隠れる
        sci(sci_, SCI_SETELEMENTCOLOUR, SC_ELEMENT_CARET_LINE_BACK, static_cast<LPARAM>(theme::textDim.ref() | 0xFF000000u));
        sci(sci_, SCI_SETCARETLINEFRAME, 1);
        sci(sci_, SCI_SETCARETLINEVISIBLE, 1);
        applyColors();
        SetWindowSubclass(sci_, sciProc, kSubclass, reinterpret_cast<DWORD_PTR>(this));
        layout();
    }
    ~AsmPaneImpl() override {
        if (sci_ && IsWindow(sci_)) RemoveWindowSubclass(sci_, sciProc, kSubclass);
    }

    void setRows(std::vector<AsmRow> rows, bool keepScroll) override {
        int top = keepScroll ? topRow() : 0, caret = keepScroll ? caretRow() : 0;
        const LRESULT x = keepScroll ? sci(sci_, SCI_GETXOFFSET) : 0;
        if (keepScroll && !rows_.empty()) {  // 逆アセンブルを前に取り足したときも、同じ命令を同じ所に見せる
            const auto moved = [&](int row) {
                const uint64_t a = row >= 0 && row < count() ? rows_[static_cast<size_t>(row)].address : 0;
                const auto it = a ? std::ranges::find(rows, a, &AsmRow::address) : rows.end();
                return it == rows.end() ? row : static_cast<int>(it - rows.begin());
            };
            top = moved(top);
            caret = moved(caret);
        }
        rows_ = std::move(rows);
        current_ = -1;
        fill();
        if (!rows_.empty()) {
            const int last = count() - 1;
            sci(sci_, SCI_SETEMPTYSELECTION, position(std::clamp(caret, 0, last)));
            scrollToRow(std::min(top, last), false);
            sci(sci_, SCI_SETXOFFSET, static_cast<WPARAM>(x));
        }
        markActive();
        updateMargins();
    }
    const std::vector<AsmRow>& rows() const override { return rows_; }

    void setHeader(const std::string& title, const std::string& note, ui::Color noteColor) override {
        if (title_ == title && note_ == note && noteColor_ == noteColor) return;
        title_ = title;
        note_ = note;
        noteColor_ = noteColor;
        invalidate();
    }
    void setStale(bool stale) override {
        if (std::exchange(stale_, stale) != stale) applyColors();
    }
    void highlight(int sourceLine) override {
        if (std::exchange(active_, sourceLine) != sourceLine) markActive();
    }
    void setCurrent(int row) override {
        sci(sci_, SCI_MARKERDELETEALL, kCurrent);
        sci(sci_, SCI_MARKERDELETEALL, kArrow);
        current_ = row >= 0 && row < count() ? row : -1;
        if (current_ >= 0) sci(sci_, SCI_MARKERADDSET, lineOf(current_), 1 << kCurrent | 1 << kArrow);
        updateMargins();
    }

    int topRow() const override { return rows_.empty() ? 0 : rowOf(sci(sci_, SCI_GETFIRSTVISIBLELINE), true); }
    int visibleRows() const override {
        if (rows_.empty()) return 0;
        const LRESULT last = sci(sci_, SCI_GETFIRSTVISIBLELINE) + std::max<LRESULT>(sci(sci_, SCI_LINESONSCREEN), 1) - 1;
        return std::max(rowOf(last, false) - topRow() + 1, 0);
    }
    void scrollToRow(int row, bool center) override {
        if (rows_.empty()) return;
        LRESULT line = static_cast<LRESULT>(lineOf(std::clamp(row, 0, count() - 1)));
        if (center) line -= sci(sci_, SCI_LINESONSCREEN) / 2;
        sci(sci_, SCI_SETFIRSTVISIBLELINE, static_cast<WPARAM>(std::max<LRESULT>(line, 0)));
    }
    void focusText() override { SetFocus(sci_); }

protected:
    void paint(ui::Canvas& c) override {
        const ui::Rect r = client(), bar{0, 0, r.w, theme::tabHeight};
        c.fill(r, theme::editorBg);
        c.fill(bar, theme::panelBg);
        c.line(0, bar.h - 0.5f, r.w, bar.h - 0.5f, theme::border);
        const auto [title, note] = headerRects();
        c.text(title_, title, theme::text);
        c.text(note_, note, noteColor_, ui::Font::UiSmall, ui::Align::Right);
    }
    void layout() override {
        if (!sci_) return;
        RECT rc{};
        GetClientRect(hwnd(), &rc);
        const int top = px(theme::tabHeight);
        SetWindowPos(sci_, nullptr, 0, top, rc.right, std::max<int>(rc.bottom - top, 0), SWP_NOZORDER | SWP_NOACTIVATE);
        sci(sci_, SCI_SETCARETLINEFRAME, static_cast<WPARAM>(std::max(px(1), 1)));
        updateMargins();
    }
    void mouse(const ui::MouseEvent& e) override {  // 見出しに入りきらない注意書きは、指したときに全部見せる
        const ui::Rect note = headerRects().second;
        const bool cut = e.kind == ui::MouseEvent::Kind::Move && !note_.empty() && note.contains(e.x, e.y) &&
                         ui::measureText(note_, ui::Font::UiSmall) > note.w;
        if (cut == tip_) return;
        tip_ = cut;
        if (!cut) return ui::hideTip();
        POINT p{px(note.x), px(theme::tabHeight)};
        ClientToScreen(hwnd(), &p);
        ui::TipOptions options;
        options.above = false;
        ui::showTip(GetAncestor(hwnd(), GA_ROOT), p, note_, options);
    }
    bool message(UINT m, WPARAM w, LPARAM l, LRESULT& result) override {
        if (m == WM_SETFOCUS) {
            focusText();
            return true;
        }
        if (m == WM_SHOWWINDOW && shown) shown(w != 0);
        if (m != WM_NOTIFY) return false;
        const auto& n = *reinterpret_cast<const SCNotification*>(l);
        if (n.nmhdr.hwndFrom != sci_) return false;
        if (n.nmhdr.code == SCN_DOUBLECLICK) doubleClicked_ = true;  // ボタンを離してから知らせる
        if (n.nmhdr.code == SCN_ZOOM) updateMargins();
        result = 0;
        return true;
    }

private:
    int count() const { return static_cast<int>(rows_.size()); }
    WPARAM lineOf(int row) const { return static_cast<WPARAM>(lineOfRow_[static_cast<size_t>(row)]); }
    // 見出しの前の空行は、down なら見出し、そうでなければ前の関数の最後の行とみなす
    int rowOf(LRESULT line, bool down) const {
        if (rows_.empty()) return -1;
        const auto it = std::ranges::upper_bound(lineOfRow_, static_cast<int>(line));
        const int row = std::max(static_cast<int>(it - lineOfRow_.begin()) - 1, 0);
        return down && row + 1 < count() && static_cast<LRESULT>(lineOf(row)) != line ? row + 1 : row;
    }
    WPARAM position(int row) const { return static_cast<WPARAM>(sci(sci_, SCI_POSITIONFROMLINE, lineOf(row))); }
    LRESULT caretLine() const {
        return sci(sci_, SCI_LINEFROMPOSITION, static_cast<WPARAM>(sci(sci_, SCI_GETCURRENTPOS)));
    }
    int caretRow() const { return rowOf(caretLine(), true); }

    std::pair<ui::Rect, ui::Rect> headerRects() const {
        const float w = std::max(client().w - 24, 0.0f), title = std::min(std::ceil(ui::measureText(title_)), w);
        return {{12, 0, title, theme::tabHeight}, {12 + title + 12, 0, std::max(w - title - 12, 0.0f), theme::tabHeight}};
    }

    void fill() {
        tints_ = tintIndexes(rows_);
        std::string text;
        size_t size = 0;
        for (const auto& r : rows_) size += r.text.size() + 2;
        text.reserve(size);
        lineOfRow_.clear();
        lineOfRow_.reserve(rows_.size());
        int line = 0;
        for (const auto& r : rows_) {
            if (!lineOfRow_.empty()) {
                line += r.isFunction ? 2 : 1;
                text.append(r.isFunction ? 2 : 1, '\n');
            }
            lineOfRow_.push_back(line);
            text += r.text;
        }
        decorated_.assign(rows_.size(), false);
        styled_ = 0;
        addresses_ = std::ranges::any_of(rows_, [](const AsmRow& r) { return r.address != 0; });

        SendMessageW(sci_, WM_SETREDRAW, FALSE, 0);
        sci(sci_, SCI_MARKERDELETEALL, static_cast<WPARAM>(-1));
        sci(sci_, SCI_MARGINTEXTCLEARALL);
        sci(sci_, SCI_SETREADONLY, 0);
        sci(sci_, SCI_CLEARALL);
        sci(sci_, SCI_ADDTEXT, text.size(), reinterpret_cast<LPARAM>(text.data()));
        sci(sci_, SCI_SETREADONLY, 1);
        sci(sci_, SCI_SETSCROLLWIDTH, 1);
        SendMessageW(sci_, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(sci_, nullptr, FALSE);
    }

    // 色と番地は、見える所の分だけを描く直前に付ける (3 万行に一度に付けると 200ms ほど止まる)
    void decorateVisible() {
        if (rows_.empty()) return;
        const int from = topRow(), to = std::min(from + std::max(visibleRows(), 0) + 2, count());  // 下に半分だけ見える行も
        if (to > styled_) {
            const WPARAM start = position(styled_), end = to < count() ? position(to) : static_cast<WPARAM>(sci(sci_, SCI_GETLENGTH));
            sci(sci_, SCI_STARTSTYLING, start);
            sci(sci_, SCI_COLOURISE, start, static_cast<LPARAM>(end));
            for (int i = styled_; i < to; ++i) {  // 見出しは lexer の付けた色の上に重ねる。読み取り専用なので塗り直されない
                const AsmRow& r = rows_[static_cast<size_t>(i)];
                if (!r.isFunction) continue;
                sci(sci_, SCI_STARTSTYLING, position(i));
                sci(sci_, SCI_SETSTYLING, r.text.size(), kHeading);
            }
            sci(sci_, SCI_STARTSTYLING, end);
            styled_ = to;
        }
        for (int i = std::max(from - 1, 0); i < to; ++i) {
            if (decorated_[static_cast<size_t>(i)]) continue;
            decorated_[static_cast<size_t>(i)] = true;
            const AsmRow& r = rows_[static_cast<size_t>(i)];
            if (r.sourceLine > 0) sci(sci_, SCI_MARKERADD, lineOf(i), kTint + tints_[static_cast<size_t>(r.sourceLine)]);
            if (!r.address) continue;
            sci(sci_, SCI_MARGINSETTEXT, lineOf(i), reinterpret_cast<LPARAM>(hex(r.address).c_str()));
            sci(sci_, SCI_MARGINSETSTYLE, lineOf(i), STYLE_LINENUMBER);
        }
    }

    void markActive() {
        sci(sci_, SCI_MARKERDELETEALL, kActive);
        for (const int row : rowsForLine(rows_, active_)) sci(sci_, SCI_MARKERADD, lineOf(row), kActive);
    }

    void applyColors() {
        const auto shade = [&](ui::Color c) { return static_cast<LPARAM>((stale_ ? fade(c) : c).ref()); };
        for (int s = 0; s <= kHeading; ++s)
            if (s <= SCE_ASM_STRINGBACKQUOTE || s == STYLE_DEFAULT || s == STYLE_LINENUMBER || s == kHeading)
                sci(sci_, SCI_STYLESETFORE, static_cast<WPARAM>(s), shade(styles_[static_cast<size_t>(s)]));
        const auto background = [&](int marker, ui::Color c) {
            sci(sci_, SCI_MARKERDEFINE, static_cast<WPARAM>(marker), SC_MARK_BACKGROUND);
            sci(sci_, SCI_MARKERSETBACK, static_cast<WPARAM>(marker), shade(c));
        };
        for (int i = 0; i < 8; ++i) background(kTint + i, theme::asmTint[i]);
        background(kActive, theme::asmActive);
        background(kCurrent, theme::execLine);
    }

    void updateMargins() {
        const bool arrow = addresses_ || current_ >= 0;
        sci(sci_, SCI_SETMARGINWIDTHN, 0, arrow ? px(18) : px(4));
        LRESULT width = 0;
        if (addresses_) {
            uint64_t last = 0;
            for (const auto& r : rows_) last = std::max(last, r.address);
            width = sci(sci_, SCI_TEXTWIDTH, STYLE_LINENUMBER, reinterpret_cast<LPARAM>((hex(last) + " ").c_str()));
        }
        sci(sci_, SCI_SETMARGINWIDTHN, 1, width);
    }

    static LRESULT CALLBACK sciProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR self) {
        try {
            return reinterpret_cast<AsmPaneImpl*>(self)->sciMessage(h, m, w, l);
        } catch (const std::exception& e) {
            OutputDebugStringA(e.what());
            return 0;
        }
    }

    // 利用者の操作かどうかは、入力のメッセージの前後を比べて決める。
    // SCN_UPDATEUI は描画のときに遅れて来て、プログラムから動かした分と区別できない
    LRESULT sciMessage(HWND h, UINT m, WPARAM w, LPARAM l) {
        if (m == WM_KEYDOWN && w == VK_RETURN) {
            if (!rows_.empty()) rowActivated(caretRow());
            return 0;
        }
        if (m == WM_CONTEXTMENU) {
            menu({GET_X_LPARAM(l), GET_Y_LPARAM(l)});
            return 0;
        }
        if (m == WM_PAINT) decorateVisible();
        if (!isInput(m)) return DefSubclassProc(h, m, w, l);
        const LRESULT top = sci(h, SCI_GETFIRSTVISIBLELINE), caret = caretLine();
        const LRESULT result = DefSubclassProc(h, m, w, l);
        if (!IsWindow(h) || rows_.empty()) return result;
        // 選んだ行が見えることを優先するので、スクロールを先に知らせる
        if (sci(h, SCI_GETFIRSTVISIBLELINE) != top) scrolledByUser();
        if (m == WM_LBUTTONDOWN || caretLine() != caret) rowSelected(caretRow());
        if (m == WM_LBUTTONUP && std::exchange(doubleClicked_, false)) rowActivated(caretRow());
        return result;
    }

    void menu(POINT at) {
        if (at.x == -1 && at.y == -1) {
            const LRESULT pos = sci(sci_, SCI_GETCURRENTPOS);
            at = {static_cast<LONG>(sci(sci_, SCI_POINTXFROMPOSITION, 0, pos)), static_cast<LONG>(sci(sci_, SCI_POINTYFROMPOSITION, 0, pos))};
            ClientToScreen(sci_, &at);
        }
        ui::popupMenu(GetAncestor(hwnd(), GA_ROOT), at,
                      {{core::tr("コピー"), [this] { sci(sci_, SCI_COPY); }, sci(sci_, SCI_GETSELECTIONEMPTY) == 0},
                       {core::tr("ソースのこの行へ"), [this] { rowActivated(caretRow()); }, !rows_.empty()}});
    }

    HWND sci_ = nullptr;
    std::array<ui::Color, kHeading + 1> styles_;  // 薄くする前の文字の色
    std::vector<AsmRow> rows_;
    std::vector<int> tints_;
    std::vector<bool> decorated_;  // 対応の色と番地を付けた行
    int styled_ = 0;               // 文字の色を付け終えた行数
    std::vector<int> lineOfRow_;  // rows の添字 → Scintilla の行 (見出しの前に空行があるのでずれる)
    std::string title_, note_;
    ui::Color noteColor_;
    int active_ = 0, current_ = -1;
    bool stale_ = false, addresses_ = false, doubleClicked_ = false, tip_ = false;
};

}  // namespace

std::unique_ptr<AsmPane> AsmPane::create(HWND parent) { return std::make_unique<AsmPaneImpl>(parent); }

}  // namespace app
