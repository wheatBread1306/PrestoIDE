#include "app/debug_panel.h"

#include <algorithm>
#include <cmath>

#include "core/i18n.h"
#include "editor/sci.h"
#include "ui/controls.h"

#pragma warning(push, 0)
#include "Scintilla.h"
#pragma warning(pop)

namespace app {

namespace theme = ui::theme;
using editor::sci;

namespace {
constexpr float kHeader = 26, kMinimum = 110;
constexpr int kFirstStyle = STYLE_LASTPREDEFINED + 1;
constexpr LRESULT kMax = 2 << 20, kKeep = 1 << 20;
}  // namespace

// ---- 一覧 ----

DebugList::~DebugList() { hideTip(); }

void DebugList::hideTip() {
    if (std::exchange(tipRow_, -1) >= 0) ui::hideTip();
}

void DebugList::mouse(const ui::MouseEvent& e) {
    using Kind = ui::MouseEvent::Kind;
    if (e.kind != Kind::Move) hideTip();
    ListView::mouse(e);
    if (e.kind != Kind::Move || !tip) return;
    const int index = static_cast<int>(std::floor((e.y + scrollPos()) / theme::rowHeight));
    if (index == tipRow_) return;
    hideTip();
    if (index < 0 || index >= count()) return;
    const ui::Row r = rowAt(index);
    const ui::Font font = r.code ? ui::Font::Code : ui::Font::Ui;
    const float start = theme::pad + static_cast<float>(r.depth) * 16 + 18;
    const float need = ui::measureText(r.text, font) + 8 + ui::measureText(r.detail, font);
    const std::string text = tip(index);
    // 行に全部見えているものは出さない
    if (text.empty() || (start + need <= client().w - theme::pad && r.text.find("…") == std::string::npos)) return;
    POINT p{px(start), px(static_cast<float>(index + 1) * theme::rowHeight - scrollPos())};
    ClientToScreen(hwnd(), &p);
    tipRow_ = index;
    ui::TipOptions o;
    o.above = false;
    o.code = r.code;
    ui::showTip(GetAncestor(hwnd(), GA_ROOT), p, text, o);
}

bool DebugList::key(const ui::KeyChord& k) {
    hideTip();
    return (onKey && onKey(k)) || ListView::key(k);
}

// ---- パネル ----

DebugPanel::DebugPanel(HWND parent) : Widget(parent), stack_(hwnd()), variables_(hwnd()) {
    stack_.setEmptyText(core::tr("止まると、ここに呼び出し元が出ます"));
    sci_ = editor::createSci(hwnd());
    if (sci_) {
        sci(sci_, SCI_SETUNDOCOLLECTION, 0);
        sci(sci_, SCI_SETREADONLY, 1);
        sci(sci_, SCI_SETENDATLASTLINE, 1);
        sci(sci_, SCI_SETMARGINLEFT, 0, px(8));
        for (const auto& [tone, color] : {std::pair{Tone::Program, theme::text}, std::pair{Tone::Error, theme::error}, std::pair{Tone::Console, theme::textDim}})
            sci(sci_, SCI_STYLESETFORE, static_cast<WPARAM>(kFirstStyle + static_cast<int>(tone)), static_cast<LPARAM>(color.ref()));
    }
    layout();
}
DebugPanel::~DebugPanel() = default;

void DebugPanel::setThread(const std::string& name) {
    if (thread_ == name) return;
    thread_ = name;
    invalidate();
}

void DebugPanel::setSplit(std::array<float, 2> s) {
    for (float& v : s) v = std::clamp(v, 0.05f, 0.9f);
    split_ = s;
    layout();
}

std::array<float, 2> DebugPanel::edges() const {
    const float w = client().w, least = std::min(kMinimum, w / 4);
    const float a = std::clamp(w * split_[0], least, std::max(w - 2 * least, least));
    const float b = std::clamp(a + w * split_[1], a + least, std::max(w - least, a + least));
    return {std::floor(a), std::floor(b)};
}

int DebugPanel::gripAt(float x) const {
    const auto e = edges();
    for (int i = 0; i < 2; ++i)
        if (x >= e[static_cast<size_t>(i)] - 2 && x < e[static_cast<size_t>(i)] + theme::splitter) return i;
    return -1;
}

void DebugPanel::layout() {
    if (!sci_) return;
    RECT rc{};
    GetClientRect(hwnd(), &rc);
    const auto e = edges();
    const int top = std::min<int>(px(kHeader), rc.bottom), gap = px(theme::splitter);
    stack_.setBounds({0, top, px(e[0]), rc.bottom});
    variables_.setBounds({px(e[0]) + gap, top, px(e[1]), rc.bottom});
    const int left = px(e[1]) + gap;
    SetWindowPos(sci_, nullptr, left, top, std::max<int>(rc.right - left, 0), rc.bottom - top, SWP_NOZORDER | SWP_NOACTIVATE);
    invalidate();
}

void DebugPanel::paint(ui::Canvas& c) {
    const ui::Rect r = client();
    c.fill(r, theme::panelBg);
    const auto e = edges();
    if (hoverThread_ && !thread_.empty()) c.fill({4, 2, e[0] - 8, kHeader - 4}, theme::hover, 4);
    if (thread_.empty()) {
        c.text(core::tr("コール スタック"), {theme::pad, 0, e[0] - 16, kHeader}, theme::textDim);
    } else {
        c.text(thread_, {theme::pad, 0, e[0] - 36, kHeader}, theme::text);
        c.icon(ui::Icon::ChevronDown, {e[0] - 26, 0, 18, kHeader}, theme::textDim, 10);
    }
    c.text(core::tr("変数"), {e[0] + theme::splitter + theme::pad, 0, e[1] - e[0] - 16, kHeader}, theme::textDim);
    const char* outputTitle = core::tr("出力");
    const float x = e[1] + theme::splitter + theme::pad, w = std::max(r.w - x - theme::pad, 0.0f), title = ui::measureText(outputTitle) + 12;
    c.text(outputTitle, {x, 0, w, kHeader}, theme::textDim);
    if (outputHint_ && w > title) c.text(core::tr("printf は flush か終了まで届きません"), {x + title, 0, w - title, kHeader}, theme::textDisabled, ui::Font::UiSmall, ui::Align::Right);
    c.line(0, kHeader - 0.5f, r.w, kHeader - 0.5f, theme::border);
    for (const float edge : e) c.line(edge + 2.5f, 0, edge + 2.5f, r.h, theme::border);
}

void DebugPanel::mouse(const ui::MouseEvent& e) {
    using Kind = ui::MouseEvent::Kind;
    const bool left = e.button == ui::MouseEvent::Button::Left;
    const bool overThread = e.kind != Kind::Leave && e.y < kHeader && e.x < edges()[0] - 2;
    if (overThread != hoverThread_) {
        hoverThread_ = overThread;
        invalidate();
    }
    if (e.kind == Kind::Down && left) drag_ = gripAt(e.x);
    if (e.kind == Kind::Move && drag_ >= 0 && client().w > 0) {
        const float w = client().w, from = drag_ == 0 ? 0 : edges()[0];
        // 左の境目を動かしても、右の境目は動かさない
        const float right = edges()[1] / w;
        split_[static_cast<size_t>(drag_)] = std::clamp((e.x - from) / w, 0.05f, 0.9f);
        if (drag_ == 0) split_[1] = std::max(right - split_[0], 0.05f);
        layout();
    }
    if (e.kind == Kind::Up && left) {
        if (std::exchange(drag_, -1) >= 0) {
            if (splitChanged) splitChanged();
        } else if (overThread && !thread_.empty() && chooseThread) {
            POINT p{px(4), px(kHeader)};
            ClientToScreen(hwnd(), &p);
            chooseThread(p);
        }
    }
}

HCURSOR DebugPanel::cursor(float x, float) { return drag_ >= 0 || gripAt(x) >= 0 ? LoadCursorW(nullptr, IDC_SIZEWE) : nullptr; }

bool DebugPanel::message(UINT m, WPARAM, LPARAM l, LRESULT& result) {
    if (m == WM_SETFOCUS) {
        stack_.focus();
        return true;
    }
    if (m != WM_NOTIFY || reinterpret_cast<const NMHDR*>(l)->hwndFrom != sci_) return false;
    result = 0;
    return true;
}

// ---- 出力 ----

void DebugPanel::append(std::string_view utf8, Tone tone) {
    std::string text(utf8);
    std::erase(text, '\r');
    if (text.empty() || !sci_) return;
    const bool tail = sci(sci_, SCI_GETFIRSTVISIBLELINE) + sci(sci_, SCI_LINESONSCREEN) >= sci(sci_, SCI_GETLINECOUNT) - 1;
    sci(sci_, SCI_SETREADONLY, 0);
    const LRESULT start = sci(sci_, SCI_GETLENGTH);
    sci(sci_, SCI_APPENDTEXT, text.size(), reinterpret_cast<LPARAM>(text.data()));
    sci(sci_, SCI_STARTSTYLING, static_cast<WPARAM>(start));
    sci(sci_, SCI_SETSTYLING, text.size(), kFirstStyle + static_cast<int>(tone));
    if (const LRESULT length = sci(sci_, SCI_GETLENGTH); length > kMax) {
        const LRESULT line = sci(sci_, SCI_LINEFROMPOSITION, static_cast<WPARAM>(length - kKeep));
        const LRESULT from = sci(sci_, SCI_POSITIONFROMLINE, static_cast<WPARAM>(line));
        // 改行のない長い出力なら、文字の途中を避けて切る
        sci(sci_, SCI_DELETERANGE, 0, from > 0 ? from : sci(sci_, SCI_POSITIONAFTER, static_cast<WPARAM>(length - kKeep)));
    }
    sci(sci_, SCI_SETREADONLY, 1);
    lineStart_ = text.back() == '\n';
    if (tail) sci(sci_, SCI_SETFIRSTVISIBLELINE, static_cast<WPARAM>(sci(sci_, SCI_GETLINECOUNT)));
}

void DebugPanel::appendLine(const std::string& text, Tone tone) { append((lineStart_ ? "" : "\n") + text + (text.ends_with('\n') ? "" : "\n"), tone); }

void DebugPanel::clearOutput() {
    sci(sci_, SCI_SETREADONLY, 0);
    sci(sci_, SCI_CLEARALL);
    sci(sci_, SCI_SETREADONLY, 1);
    sci(sci_, SCI_SETSCROLLWIDTH, 1);
    lineStart_ = true;
}

std::string DebugPanel::outputTail(size_t bytes) const {
    const auto length = static_cast<size_t>(sci(sci_, SCI_GETLENGTH));
    std::string s(length, '\0');
    if (length) sci(sci_, SCI_GETTEXT, length + 1, reinterpret_cast<LPARAM>(s.data()));
    if (s.size() <= bytes) return s;
    size_t from = s.size() - bytes;
    while (from < s.size() && (static_cast<unsigned char>(s[from]) & 0xC0) == 0x80) ++from;
    return s.substr(from);
}

void DebugPanel::setOutputHint(bool show) {
    if (outputHint_ == show) return;
    outputHint_ = show;
    invalidate();
}

}  // namespace app
