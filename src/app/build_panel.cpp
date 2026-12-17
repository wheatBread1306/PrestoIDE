#include "app/build_panel.h"

#include <windows.h>

#include <commctrl.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>

#include "core/i18n.h"
#include "core/text.h"
#include "editor/sci.h"

#pragma warning(push, 0)
#include "Scintilla.h"
#pragma warning(pop)

namespace app {

namespace theme = ui::theme;
using editor::sci;
using Clock = std::chrono::steady_clock;

namespace {

constexpr UINT_PTR kFlush = 1;
constexpr UINT kInterval = 50;                             // 出力をまとめる間隔
constexpr std::chrono::milliseconds kBudget{6};            // 1 回で使ってよい時間
constexpr size_t kMax = 2 * 1024 * 1024, kKeep = kMax * 3 / 4;
constexpr int kFirstStyle = STYLE_LASTPREDEFINED + 1;

constexpr float kPad = 12, kIcon = 24, kButtonW = 84, kButtonH = 26, kTitleH = 22, kGap = 8, kHeaderH = 30;

ui::Color colorOf(BuildPanel::Style s) {
    switch (s) {
        case BuildPanel::Style::Progress:
        case BuildPanel::Style::Note: return theme::textDim;
        case BuildPanel::Style::Title: return theme::info;
        case BuildPanel::Style::Ok: return theme::ok;
        case BuildPanel::Style::Error: return theme::error;
        case BuildPanel::Style::Warning: return theme::warning;
        case BuildPanel::Style::Plain: break;
    }
    return theme::code;
}

// "[12/40] ..." の "12/40"。違えば空
std::string_view progressOf(std::string_view line) {
    if (!line.starts_with('[')) return {};
    const size_t close = line.find(']');
    if (close == std::string_view::npos || close < 4 || close > 24) return {};
    const std::string_view inside = line.substr(1, close - 1);
    const size_t slash = inside.find('/');
    const bool digits = std::ranges::all_of(inside, [](char c) { return (c >= '0' && c <= '9') || c == '/'; });
    return digits && slash != 0 && slash != std::string_view::npos && slash + 1 < inside.size() && inside.rfind('/') == slash ? inside
                                                                                                                              : std::string_view{};
}

}  // namespace

// ---- カード ----

void ProblemCards::set(std::vector<Card> cards) {
    cards_ = std::move(cards);
    hover_ = -1;
    layout();
    invalidate();
}

namespace {
float textWidth(float width) { return std::max(width - kPad * 2 - kIcon - kPad, 60.0f); }
float detailHeight(const project::Problem& p, float width) {
    return p.detail.empty() ? 0 : std::ceil(ui::measureParagraph(p.detail, textWidth(width))) + 4;
}
float fixHeight(const project::Problem& p, float width) {
    return p.fix.empty() ? 0 : std::ceil(ui::measureParagraph(core::trf("直し方: {}", p.fix), textWidth(width))) + 4;
}
float cardHeight(const ProblemCards::Card& c, float width) {
    return 10 + kTitleH + 4 + detailHeight(c.problem, width) + fixHeight(c.problem, width) + 8;
}
}  // namespace

float ProblemCards::height(float width) const {
    float sum = kGap;
    for (const auto& c : cards_) sum += cardHeight(c, width) + kGap;
    return sum;
}

void ProblemCards::layout() {
    const ui::Rect r = client();
    setScroll(height(r.w), r.h, scrollPos());
}

ui::Rect ProblemCards::button(size_t index) const {
    const float w = client().w;
    float y = kGap - scrollPos();
    for (size_t i = 0; i < index; ++i) y += cardHeight(cards_[i], w) + kGap;
    return {w - kPad * 2 - kButtonW, y + 8, kButtonW, kButtonH};  // 長い説明で隠れないよう、題の右に置く
}

int ProblemCards::hit(float x, float y) const {
    for (size_t i = 0; i < cards_.size(); ++i)
        if (cards_[i].retry && button(i).contains(x, y)) return static_cast<int>(i);
    return -1;
}

void ProblemCards::paint(ui::Canvas& c) {
    const ui::Rect r = client();
    c.fill(r, theme::panelBg);
    float y = kGap - scrollPos();
    for (size_t i = 0; i < cards_.size(); ++i) {
        const Card& card = cards_[i];
        const float h = cardHeight(card, r.w), text = textWidth(r.w), x = kPad + kIcon + 4;
        const ui::Rect box{kPad - 4, y, r.w - kPad * 2 + 8, h};
        c.fill(box, theme::editorBg, 6);
        c.frame(box.inset(0.5f, 0.5f), theme::border, 6);
        c.icon(ui::Icon::Error, {kPad, y + 10, kIcon, kTitleH}, theme::error, 14);
        c.text(card.problem.title, {x, y + 10, text - (card.retry ? kButtonW + 8 : 0), kTitleH}, theme::text, ui::Font::UiBold);
        float at = y + 10 + kTitleH + 4;
        if (const float d = detailHeight(card.problem, r.w); d > 0) {
            c.paragraph(card.problem.detail, {x, at, text, d}, theme::textDim);
            at += d;
        }
        if (const float f = fixHeight(card.problem, r.w); f > 0) c.paragraph(core::trf("直し方: {}", card.problem.fix), {x, at, text, f}, theme::text);
        if (card.retry) {
            const ui::Rect b = button(i);
            c.fill(b, hover_ == static_cast<int>(i) ? theme::hover : theme::panelBg, 5);
            c.frame(b.inset(0.5f, 0.5f), focused() ? theme::accent : theme::border, 5);
            c.text(core::tr("もう一度試す"), b, theme::text, ui::Font::Ui, ui::Align::Center);
        }
        y += h + kGap;
    }
}

void ProblemCards::mouse(const ui::MouseEvent& e) {
    using Kind = ui::MouseEvent::Kind;
    const int h = e.kind == Kind::Leave ? -1 : hit(e.x, e.y);
    if (h != hover_) {
        hover_ = h;
        invalidate();
    }
    if (e.kind == Kind::Up && e.button == ui::MouseEvent::Button::Left && h >= 0) retry();
}

bool ProblemCards::key(const ui::KeyChord& k) {
    if ((k.vk != VK_RETURN && k.vk != VK_SPACE) || k.ctrl || k.alt || k.shift) return false;
    if (std::ranges::none_of(cards_, &Card::retry)) return false;
    retry();
    return true;
}

// ---- パネル ----

BuildPanel::BuildPanel(HWND parent, std::function<void(const std::filesystem::path&, int, int)> open)
    : Widget(parent), open_(std::move(open)), cards_(hwnd()) {
    cards_.show(false);
    cards_.retry.connect([this] { retry(); });
    sci_ = editor::createSci(hwnd());
    if (!sci_) return;
    SetWindowSubclass(sci_, outputProc, 2, reinterpret_cast<DWORD_PTR>(this));
    sci(sci_, SCI_SETUNDOCOLLECTION, 0);
    sci(sci_, SCI_SETREADONLY, 1);
    sci(sci_, SCI_SETENDATLASTLINE, 1);  // 末尾へ送っても、上が空かないように
    sci(sci_, SCI_SETMARGINLEFT, 0, px(10));
    for (int i = 0; i <= static_cast<int>(Style::Note); ++i)
        sci(sci_, SCI_STYLESETFORE, static_cast<WPARAM>(kFirstStyle + i), static_cast<LPARAM>(colorOf(static_cast<Style>(i)).ref()));
}

LRESULT CALLBACK BuildPanel::outputProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR self) {
    if (m == WM_NCDESTROY) RemoveWindowSubclass(h, outputProc, id);
    if (m == WM_KEYDOWN && w == VK_RETURN) {
        try {
            const LRESULT pos = sci(h, SCI_GETCURRENTPOS);
            reinterpret_cast<BuildPanel*>(self)->openAt(static_cast<int>(sci(h, SCI_LINEFROMPOSITION, static_cast<WPARAM>(pos))));
        } catch (const std::exception&) {  // ウィンドウの手続きから漏らさない
        }
        return 0;
    }
    return DefSubclassProc(h, m, w, l);
}

void BuildPanel::setProblems(std::vector<ProblemCards::Card> cards) {
    cards_.set(std::move(cards));
    place();
}

void BuildPanel::setHeader(std::string title, std::string status, ui::Color statusColor, std::vector<HeaderButton> buttons) {
    const bool show = !title.empty() || !status.empty() || !buttons.empty();
    if (hasHeader_ == show && headerTitle_ == title && headerStatus_ == status && headerStatusColor_ == statusColor &&
        headerButtons_ == buttons)
        return;
    const bool resized = hasHeader_ != show;
    hasHeader_ = show;
    headerTitle_ = std::move(title);
    headerStatus_ = std::move(status);
    headerStatusColor_ = statusColor;
    headerButtons_ = std::move(buttons);
    if (!hasHeader_ || headerHover_ >= static_cast<int>(headerButtons_.size()) ||
        (headerHover_ >= 0 && !headerButtons_[static_cast<size_t>(headerHover_)].enabled)) {
        headerHover_ = -1;
    }
    if (resized) place();
    invalidate();
}

std::vector<ui::Rect> BuildPanel::headerButtonRects() const {
    std::vector<ui::Rect> rects(headerButtons_.size());
    if (!hasHeader_ || headerButtons_.empty()) return rects;
    float right = client().w - 10.0f;
    for (size_t i = headerButtons_.size(); i-- > 0;) {
        const auto& b = headerButtons_[i];
        const float pad = b.icon != ui::Icon::None ? 30.0f : 16.0f;
        const float w = std::ceil(ui::measureText(b.text, ui::Font::UiSmall)) + pad;
        const float x = right - w;
        rects[i] = {x, (kHeaderH - 22.0f) / 2.0f, w, 22.0f};
        right = x - 6.0f;
    }
    return rects;
}

int BuildPanel::hitHeaderButton(float x, float y) const {
    if (!hasHeader_) return -1;
    const auto rects = headerButtonRects();
    for (size_t i = 0; i < rects.size(); ++i) {
        if (headerButtons_[i].enabled && rects[i].x >= 4.0f && rects[i].contains(x, y)) return static_cast<int>(i);
    }
    return -1;
}

void BuildPanel::paint(ui::Canvas& c) {
    const ui::Rect r = client();
    c.fill(r, theme::editorBg);
    if (!hasHeader_) return;
    c.fill({0, 0, r.w, kHeaderH}, theme::panelBg);
    c.line(0, kHeaderH - 0.5f, r.w, kHeaderH - 0.5f, theme::border);
    const auto rects = headerButtonRects();
    float textRight = r.w - 10.0f;
    for (const auto& b : rects) {
        if (b.x >= 4.0f) textRight = std::min(textRight, b.x - 10.0f);
    }
    float x = 12.0f;
    if (!headerTitle_.empty() && textRight > x) {
        const float tw = std::min(std::ceil(ui::measureText(headerTitle_, ui::Font::UiBold)) + 1.0f, textRight - x);
        if (tw > 0) c.text(headerTitle_, {x, 0, tw, kHeaderH}, theme::text, ui::Font::UiBold);
        x += tw + 12.0f;
    }
    if (!headerStatus_.empty() && x < textRight) {
        c.text(headerStatus_, {x, 0, textRight - x, kHeaderH}, headerStatusColor_, ui::Font::UiSmall);
    }
    for (size_t i = 0; i < headerButtons_.size(); ++i) {
        const auto& btn = headerButtons_[i];
        const ui::Rect& b = rects[i];
        if (b.x < 4.0f || b.w <= 0) continue;
        c.fill(b, btn.enabled && headerHover_ == static_cast<int>(i) ? theme::hover : theme::editorBg, 4);
        c.frame(b.inset(0.5f, 0.5f), theme::border, 4);
        const ui::Color fg = btn.enabled ? theme::text : theme::textDisabled;
        if (btn.icon != ui::Icon::None) {
            c.icon(btn.icon, {b.x + 7.0f, b.y, 14.0f, b.h}, fg, 11);
            c.text(btn.text, {b.x + 23.0f, b.y, b.w - 28.0f, b.h}, fg, ui::Font::UiSmall);
        } else {
            c.text(btn.text, {b.x + 8.0f, b.y, b.w - 16.0f, b.h}, fg, ui::Font::UiSmall, ui::Align::Center);
        }
    }
}

void BuildPanel::mouse(const ui::MouseEvent& e) {
    using Kind = ui::MouseEvent::Kind;
    const int h = e.kind == Kind::Leave ? -1 : hitHeaderButton(e.x, e.y);
    if (h != headerHover_) {
        headerHover_ = h;
        invalidate({0, 0, client().w, kHeaderH});
    }
    if (e.kind == Kind::Up && e.button == ui::MouseEvent::Button::Left && h >= 0) {
        headerAction(headerButtons_[static_cast<size_t>(h)].id);
    }
}

HCURSOR BuildPanel::cursor(float x, float y) {
    return hitHeaderButton(x, y) >= 0 ? LoadCursorW(nullptr, IDC_HAND) : nullptr;
}

void BuildPanel::layout() { place(); }

void BuildPanel::place() {
    if (!sci_) return;
    RECT rc{};
    GetClientRect(hwnd(), &rc);
    if (rc.right <= 0 || rc.bottom <= 0) return;
    const bool tail = follow_ = atTail();
    int top = hasHeader_ ? px(kHeaderH) : 0;
    if (!cards_.empty()) {
        const ui::Rect r = client();
        const int avail = std::max<int>(rc.bottom - top, 0);
        const int cardsH = std::min<int>(px(cards_.height(r.w)), avail * 6 / 10);
        cards_.setBounds({0, top, rc.right, top + cardsH});
        top += cardsH;
    }
    cards_.show(!cards_.empty());
    SetWindowPos(sci_, nullptr, 0, top, rc.right, std::max<int>(rc.bottom - top, 0), SWP_NOZORDER | SWP_NOACTIVATE);
    if (tail) scrollToTail();
}

void BuildPanel::focusOutput() { SetFocus(sci_); }

// ---- 出力 ----

void BuildPanel::clear() {
    queue_.clear();
    queuedBytes_ = 0;
    partial_.clear();
    progress_.clear();
    places_.clear();
    dropped_ = 0;
    lastIsProgress_ = false;
    follow_ = true;
    sci(sci_, SCI_SETREADONLY, 0);
    sci(sci_, SCI_CLEARALL);
    sci(sci_, SCI_SETREADONLY, 1);
    sci(sci_, SCI_SETSCROLLWIDTH, 1);
}

void BuildPanel::setBases(std::filesystem::path source, std::filesystem::path build) {
    source_ = std::move(source);
    build_ = std::move(build);
}

void BuildPanel::append(std::string_view utf8) {
    while (!utf8.empty()) {
        const size_t eol = utf8.find('\n');
        partial_ += utf8.substr(0, eol);
        if (eol == std::string_view::npos) break;
        utf8.remove_prefix(eol + 1);
        while (partial_.ends_with('\r')) partial_.pop_back();
        queuedBytes_ += partial_.size() + 1;
        queue_.push_back({std::exchange(partial_, {})});
    }
    if (queuedBytes_ > kMax) {  // 出し切れないほど届いたら、古い方は見ずに捨てる
        size_t n = 0;
        while (queuedBytes_ > kKeep) queuedBytes_ -= queue_[n++].text.size() + 1;
        queue_.erase(queue_.begin(), queue_.begin() + static_cast<std::ptrdiff_t>(n));
    }
    schedule();
}

void BuildPanel::addLine(const std::string& text, Style style) {
    if (!partial_.empty()) append("\n");
    queuedBytes_ += text.size() + 1;
    queue_.push_back({text, style, true});
    schedule();
}

void BuildPanel::schedule() {
    if (queue_.empty() || std::exchange(scheduled_, true)) return;
    startTimer(kFlush, kInterval);
}

void BuildPanel::onTimer(UINT_PTR id) {
    stopTimer(id);
    scheduled_ = false;
    drain(false);
    if (queue_.empty()) return;
    scheduled_ = true;
    startTimer(kFlush, 10);  // 残りは、入力と描画をはさんでから
}

void BuildPanel::drain(bool all) {
    if (queue_.empty()) return;
    if (IsWindowVisible(sci_)) follow_ = atTail();
    const auto end = Clock::now() + kBudget;

    const int firstLine = static_cast<int>(sci(sci_, SCI_GETLINECOUNT)) - 1;  // 末尾は空の行
    bool replace = false;  // 画面の最後の行 (進み具合) を、この分で書き換える
    std::vector<Item> lines;
    std::vector<std::pair<size_t, Location>> found;
    const std::string before = progress_;
    size_t used = 0;
    for (; used < queue_.size(); ++used) {
        if (!all && (used & 31) == 31 && Clock::now() >= end) break;
        Item item = std::move(queue_[used]);
        queuedBytes_ -= item.text.size() + 1;
        bool isProgress = false;
        if (!item.parsed) {
            if (const auto p = progressOf(item.text); !p.empty()) {
                progress_ = p;
                isProgress = true;
                item.style = Style::Progress;
            } else {
                const bool cmake = item.text.starts_with("CMake ");
                // CMake の見出しは、本文が続いて初めて 1 件になる
                const auto list = project::parseDiagnostics(cmake ? item.text + "\n  .\n" : item.text, cmake ? source_ : build_);
                if (!list.empty()) {
                    const auto& d = list.front();
                    item.style = d.severity == project::Severity::Error     ? Style::Error
                                 : d.severity == project::Severity::Warning ? Style::Warning
                                                                            : Style::Note;
                    if (!d.file.empty() && d.line > 0) found.push_back({lines.size(), {d.file, d.line, d.col}});
                } else if (item.text.starts_with("FAILED: ")) {
                    item.style = Style::Error;
                }
            }
        }
        if (isProgress && lastIsProgress_) {
            if (lines.empty()) replace = true;
            else lines.pop_back();  // 進み具合の行に場所はないので、found はそのままでよい
        }
        lastIsProgress_ = isProgress;
        lines.push_back(std::move(item));
    }
    queue_.erase(queue_.begin(), queue_.begin() + static_cast<std::ptrdiff_t>(used));

    sci(sci_, SCI_SETREADONLY, 0);
    int base = firstLine;
    if (replace && firstLine > 0) {
        base = firstLine - 1;
        const LRESULT from = sci(sci_, SCI_POSITIONFROMLINE, static_cast<WPARAM>(base)), length = sci(sci_, SCI_GETLENGTH);
        sci(sci_, SCI_DELETERANGE, static_cast<WPARAM>(from), length - from);
    }
    std::string text;
    for (const auto& l : lines) text += l.text + "\n";
    const LRESULT start = sci(sci_, SCI_GETLENGTH);
    sci(sci_, SCI_APPENDTEXT, text.size(), reinterpret_cast<LPARAM>(text.data()));
    sci(sci_, SCI_STARTSTYLING, static_cast<WPARAM>(start));
    for (const auto& l : lines) sci(sci_, SCI_SETSTYLING, l.text.size() + 1, kFirstStyle + static_cast<int>(l.style));
    for (auto& [index, place] : found) places_[base + dropped_ + static_cast<int>(index)] = std::move(place);
    trim();
    sci(sci_, SCI_SETREADONLY, 1);
    if (follow_) scrollToTail();
    if (progress_ != before) progressed();
}

void BuildPanel::trim() {
    const LRESULT length = sci(sci_, SCI_GETLENGTH);
    if (length <= static_cast<LRESULT>(kMax)) return;
    const LRESULT line = sci(sci_, SCI_LINEFROMPOSITION, static_cast<WPARAM>(length - static_cast<LRESULT>(kKeep))) + 1;
    sci(sci_, SCI_DELETERANGE, 0, sci(sci_, SCI_POSITIONFROMLINE, static_cast<WPARAM>(line)));
    dropped_ += static_cast<int>(line);
    places_.erase(places_.begin(), places_.lower_bound(dropped_));
}

bool BuildPanel::atTail() const {
    RECT rc{};
    GetClientRect(sci_, &rc);
    if (rc.bottom < px(20)) return follow_;  // まだ大きさがない
    return sci(sci_, SCI_GETFIRSTVISIBLELINE) + sci(sci_, SCI_LINESONSCREEN) >= sci(sci_, SCI_GETLINECOUNT) - 1;
}

void BuildPanel::scrollToTail() { sci(sci_, SCI_SETFIRSTVISIBLELINE, static_cast<WPARAM>(sci(sci_, SCI_GETLINECOUNT))); }

bool BuildPanel::openAt(int line) {
    const auto it = places_.find(line + dropped_);
    if (it == places_.end()) return false;
    const Location place = it->second;
    open_(place.file, place.line - 1, std::max(place.col - 1, 0));
    return true;
}

bool BuildPanel::message(UINT m, WPARAM, LPARAM l, LRESULT& result) {
    if (m != WM_NOTIFY) return false;
    const auto* n = reinterpret_cast<const SCNotification*>(l);
    if (n->nmhdr.hwndFrom != sci_) return false;
    result = 0;
    if (n->nmhdr.code == SCN_DOUBLECLICK) openAt(static_cast<int>(n->line));
    return true;
}

std::string BuildPanel::tail(size_t bytes) {
    const size_t length = static_cast<size_t>(sci(sci_, SCI_GETLENGTH));
    std::string s(length, '\0');
    if (length) sci(sci_, SCI_GETTEXT, length + 1, reinterpret_cast<LPARAM>(s.data()));
    for (const auto& i : queue_) s += i.text + "\n";  // まだ画面に出していない分
    if (!partial_.empty()) s += partial_;
    if (s.size() > bytes) {
        size_t from = s.size() - bytes;
        while (from < s.size() && (static_cast<unsigned char>(s[from]) & 0xC0) == 0x80) ++from;
        s.erase(0, from);
    }
    return s;
}

bool BuildPanel::openLineWith(const std::string& text) {
    drain(true);
    for (const auto& [line, place] : places_) {
        const WPARAM at = static_cast<WPARAM>(line - dropped_);
        std::string s(static_cast<size_t>(sci(sci_, SCI_LINELENGTH, at)) + 1, '\0');
        sci(sci_, SCI_GETLINE, at, reinterpret_cast<LPARAM>(s.data()));
        if (s.find(text) != std::string::npos) return openAt(line - dropped_);
    }
    return false;
}

}  // namespace app
