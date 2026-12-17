#include "editor/find_bar.h"

#include <algorithm>

#include "core/i18n.h"
#include "editor/document.h"
#include "editor/sci_impl.h"

namespace editor {

namespace theme = ui::theme;

namespace {
enum { kCase = 1, kWord, kRegex, kPrev, kNext, kClose, kReplace, kReplaceAll };
constexpr size_t kMaxMatches = 20000;
constexpr UINT_PTR kRecount = 1;
constexpr float kRow = 36;
}  // namespace

FindBar::FindBar(HWND parent, Host host)
    : Widget(parent), host_(std::move(host)), find_(hwnd(), core::tr("ファイル内を検索")), with_(hwnd(), core::tr("置換後の文字")) {
    find_.changed.connect([this] {
        query_ = find_.text();
        search(true);
    });
    find_.onKey = [this](const ui::KeyChord& k) { return inputKey(k, false); };
    with_.onKey = [this](const ui::KeyChord& k) { return inputKey(k, true); };
    find_.onFocus = [this] {
        if (host_.activated) host_.activated();
    };
    with_.onFocus = [this] {
        if (host_.activated) host_.activated();
    };
    with_.show(false);
}

void FindBar::open(bool replace) {
    const HWND h = host_.sci;
    const LRESULT a = sci(h, SCI_GETSELECTIONSTART), b = sci(h, SCI_GETSELECTIONEND);
    origin_ = a;
    std::string initial = query_;
    if (b > a && b - a < 1000 && sci(h, SCI_LINEFROMPOSITION, static_cast<WPARAM>(a)) == sci(h, SCI_LINEFROMPOSITION, static_cast<WPARAM>(b)))
        initial.assign(reinterpret_cast<const char*>(sci(h, SCI_GETRANGEPOINTER, static_cast<WPARAM>(a), b - a)), static_cast<size_t>(b - a));
    replace_ = replace;
    with_.show(replace);
    show(true);
    layout();
    find_.setText(initial, true);
    query_ = initial;
    search(false);
    find_.focusInput();
}

void FindBar::closed() {
    show(false);
    stopTimer(kRecount);
    matches_.clear();
    current_ = -1;
    if (ownsHighlight_) {
        ownsHighlight_ = false;
        const HWND h = host_.sci;
        sci(h, SCI_SETINDICATORCURRENT, ids::find);
        sci(h, SCI_INDICATORCLEARRANGE, 0, sci(h, SCI_GETLENGTH));
    }
}

void FindBar::clearMatches() {
    stopTimer(kRecount);
    ownsHighlight_ = false;
    if (matches_.empty() && current_ < 0) return;
    matches_.clear();
    current_ = -1;
    invalidate();
}

bool FindBar::inputKey(const ui::KeyChord& k, bool replaceBox) {
    if (k.vk == VK_ESCAPE) {
        host_.close();
        return true;
    }
    if (k.vk == VK_RETURN && !k.alt) {
        if (replaceBox && !k.shift) k.ctrl ? replaceAll() : replaceOne();
        else step(k.shift ? -1 : 1);
        return true;
    }
    if (k.vk == VK_TAB && replace_) {
        (replaceBox ? find_ : with_).focusInput();
        return true;
    }
    return false;
}

int FindBar::flags() const {
    return (case_ ? SCFIND_MATCHCASE : 0) | (word_ && !regex_ ? SCFIND_WHOLEWORD : 0) |
           (regex_ ? SCFIND_REGEXP | SCFIND_CXX11REGEX : 0);
}

void FindBar::recount() {
    matches_.clear();
    invalid_ = truncated_ = false;
    const HWND h = host_.sci;
    if (query_.empty()) return;
    const ULONGLONG started = GetTickCount64();
    const LRESULT end = sci(h, SCI_GETLENGTH);
    sci(h, SCI_SETSEARCHFLAGS, static_cast<WPARAM>(flags()));
    sci(h, SCI_SETSTATUS, SC_STATUS_OK);
    for (LRESULT from = 0; from <= end;) {
        sci(h, SCI_SETTARGETRANGE, static_cast<WPARAM>(from), end);
        const LRESULT at = sci(h, SCI_SEARCHINTARGET, query_.size(), reinterpret_cast<LPARAM>(query_.data()));
        if (at < 0) {
            invalid_ = at == -2 || sci(h, SCI_GETSTATUS) != SC_STATUS_OK;
            sci(h, SCI_SETSTATUS, SC_STATUS_OK);
            break;
        }
        const LRESULT stop = sci(h, SCI_GETTARGETEND);
        if (stop > at) matches_.push_back({at, stop});
        const LRESULT next = stop > from ? stop : sci(h, SCI_POSITIONAFTER, static_cast<WPARAM>(from));
        if (next <= from) break;
        from = next;
        if (matches_.size() >= kMaxMatches || GetTickCount64() - started > 80) {  // 大きなファイルでも入力を止めない
            truncated_ = true;
            break;
        }
    }
}

void FindBar::highlight() {
    if (host_.beforeHighlight) host_.beforeHighlight();
    const HWND h = host_.sci;
    sci(h, SCI_SETINDICATORCURRENT, ids::find);
    sci(h, SCI_INDICATORCLEARRANGE, 0, sci(h, SCI_GETLENGTH));
    for (size_t i = 0; i < matches_.size(); ++i)
        if (static_cast<int>(i) != current_)  // 今の一致は選択の色で見せる
            sci(h, SCI_INDICATORFILLRANGE, static_cast<WPARAM>(matches_[i].start), matches_[i].end - matches_[i].start);
    ownsHighlight_ = !matches_.empty();
}

void FindBar::search(bool jump) {
    recount();
    current_ = -1;
    const LRESULT a = sci(host_.sci, SCI_GETSELECTIONSTART), b = sci(host_.sci, SCI_GETSELECTIONEND);
    if (jump && !matches_.empty()) {
        auto it = std::ranges::lower_bound(matches_, origin_, {}, &Match::start);
        if (it == matches_.end()) it = matches_.begin();
        current_ = static_cast<int>(it - matches_.begin());
        host_.reveal(it->start, it->end);
    } else {
        const auto it = std::ranges::lower_bound(matches_, a, {}, &Match::start);
        if (it != matches_.end() && it->start == a && it->end == b) current_ = static_cast<int>(it - matches_.begin());
    }
    find_.setInvalid(!query_.empty() && (invalid_ || matches_.empty()));
    highlight();
    invalidate();
}

void FindBar::step(int direction) {
    const bool shown = visible();
    if (!shown) recount();
    if (matches_.empty()) return;
    const LRESULT a = sci(host_.sci, SCI_GETSELECTIONSTART), b = sci(host_.sci, SCI_GETSELECTIONEND);
    const int n = count();
    if (direction > 0) {
        // 一致を選択中ならその次、そうでなければカーソル以降の最初
        const auto it = std::ranges::find_if(matches_, [&](const Match& m) { return b > a ? m.start > a : m.start >= a; });
        current_ = it == matches_.end() ? 0 : static_cast<int>(it - matches_.begin());
    } else {
        const auto it = std::ranges::lower_bound(matches_, a, {}, &Match::start);
        current_ = it == matches_.begin() ? n - 1 : static_cast<int>(it - matches_.begin()) - 1;
    }
    const Match m = matches_[static_cast<size_t>(current_)];
    origin_ = m.start;
    host_.reveal(m.start, m.end);
    if (shown) {
        highlight();
        invalidate();
    }
}

void FindBar::documentChanged(bool switched) {
    if (!visible()) return;
    if (switched) {
        origin_ = sci(host_.sci, SCI_GETSELECTIONSTART);
        search(false);
    } else {
        startTimer(kRecount, 100);
    }
}

void FindBar::onTimer(UINT_PTR id) {
    if (id != kRecount) return;
    stopTimer(kRecount);
    if (visible()) search(false);
}

void FindBar::replaceOne() {
    const HWND h = host_.sci;
    recount();
    const LRESULT a = sci(h, SCI_GETSELECTIONSTART), b = sci(h, SCI_GETSELECTIONEND);
    const bool onMatch = std::ranges::any_of(matches_, [&](const Match& m) { return m.start == a && m.end == b; });
    if (onMatch) {
        // 正規表現の参照 (\1) が使えるよう、同じ範囲でもう一度探してから置き換える
        sci(h, SCI_SETTARGETRANGE, static_cast<WPARAM>(a), sci(h, SCI_GETLENGTH));
        sci(h, SCI_SEARCHINTARGET, query_.size(), reinterpret_cast<LPARAM>(query_.data()));
        const std::string with = with_.text();
        sci(h, regex_ ? SCI_REPLACETARGETRE : SCI_REPLACETARGET, with.size(), reinterpret_cast<LPARAM>(with.data()));
        const LRESULT end = sci(h, SCI_GETTARGETEND);
        sci(h, SCI_SETSEL, static_cast<WPARAM>(end), end);
        origin_ = end;
        recount();
    }
    step(1);
}

void FindBar::replaceAll() {
    const HWND h = host_.sci;
    if (query_.empty() || sci(h, SCI_GETREADONLY)) return;
    const std::string with = with_.text();
    sci(h, SCI_SETSEARCHFLAGS, static_cast<WPARAM>(flags()));
    host_.batch(true);
    sci(h, SCI_BEGINUNDOACTION);
    for (LRESULT from = 0; from <= sci(h, SCI_GETLENGTH);) {
        sci(h, SCI_SETTARGETRANGE, static_cast<WPARAM>(from), sci(h, SCI_GETLENGTH));
        const LRESULT at = sci(h, SCI_SEARCHINTARGET, query_.size(), reinterpret_cast<LPARAM>(query_.data()));
        if (at < 0) break;
        const bool empty = sci(h, SCI_GETTARGETEND) == at;
        sci(h, regex_ ? SCI_REPLACETARGETRE : SCI_REPLACETARGET, with.size(), reinterpret_cast<LPARAM>(with.data()));
        from = sci(h, SCI_GETTARGETEND);
        if (empty) {  // 幅のない一致 (^ など) で同じ場所に留まらない
            const LRESULT next = sci(h, SCI_POSITIONAFTER, static_cast<WPARAM>(from));
            if (next <= from) break;
            from = next;
        }
    }
    sci(h, SCI_ENDUNDOACTION);
    host_.batch(false);
    sci(h, SCI_SETSTATUS, SC_STATUS_OK);
    search(false);
}

std::vector<FindBar::Button> FindBar::buttons() const {
    const float w = client().w, y = 6, s = 24;
    std::vector<Button> r{
        {{w - 30, y, s, s}, kClose, {}, core::tr("閉じる (Esc)"), ui::Icon::Close},
        {{w - 56, y, s, s}, kNext, {}, core::tr("次の一致項目 (F3)"), ui::Icon::ChevronDown},
        {{w - 82, y, s, s}, kPrev, {}, core::tr("前の一致項目 (Shift+F3)"), static_cast<ui::Icon>(0xE70E)},
        {{w - 178, y, s, s}, kRegex, ".*", core::tr("正規表現を使用する"), ui::Icon::None, regex_},
        {{w - 204, y, s, s}, kWord, "W", core::tr("単語単位で検索する"), ui::Icon::None, word_},
        {{w - 230, y, s, s}, kCase, "Aa", core::tr("大文字と小文字を区別する"), ui::Icon::None, case_},
    };
    if (replace_) {
        r.push_back({{w - 230, y + kRow, 60, s}, kReplace, core::tr("置換"), {}});
        r.push_back({{w - 164, y + kRow, 100, s}, kReplaceAll, core::tr("すべて置換"), {}});
    }
    return r;
}

int FindBar::hit(float x, float y) const {
    for (const auto& b : buttons())
        if (b.rect.contains(x, y)) return b.id;
    return 0;
}

void FindBar::layout() {
    const auto box = [&](ui::TextBox& t, float y) {
        t.setBounds({px(8), px(y), std::max(px(client().w - 238), px(60)), px(y + 26)});
    };
    box(find_, 5);
    box(with_, 5 + kRow);
    invalidate();
}

void FindBar::paint(ui::Canvas& c) {
    const ui::Rect r = client();
    c.fill(r, theme::popupBg);
    c.frame(r.inset(0.5f, 0.5f), theme::border);
    for (const auto& b : buttons()) {
        const bool text = b.id >= kReplace;
        if (b.on) c.fill(b.rect, theme::selection, 4);
        else if (hover_ == b.id) c.fill(b.rect, theme::hover, 4);
        else if (text) c.fill(b.rect, theme::border, 4);
        if (b.icon != ui::Icon::None) c.icon(b.icon, b.rect, theme::text, 12);
        else c.text(b.text, b.rect, b.on || text ? theme::text : theme::textDim, ui::Font::UiSmall, ui::Align::Center);
    }
    std::string info;
    if (!query_.empty()) {
        if (invalid_) info = core::tr("式が不正");
        else if (matches_.empty()) info = core::tr("0 件");
        else if (current_ >= 0)
            info = std::to_string(current_ + 1) + "/" + std::to_string(matches_.size()) + (truncated_ ? "+" : "");
        else if (truncated_)
            info = std::to_string(matches_.size()) + "+";
        else
            info = core::trf("{} 件", matches_.size());
    }
    c.text(info, {r.w - 152, 6, 68, 24}, invalid_ || matches_.empty() ? theme::error : theme::textDim, ui::Font::UiSmall, ui::Align::Center);
}

void FindBar::press(int id) {
    switch (id) {
        case kCase: case_ = !case_; search(false); break;
        case kWord: word_ = !word_; search(false); break;
        case kRegex: regex_ = !regex_; search(false); break;
        case kPrev: step(-1); break;
        case kNext: step(1); break;
        case kReplace: replaceOne(); break;
        case kReplaceAll: replaceAll(); break;
        case kClose: host_.close(); break;
        default: break;
    }
}

void FindBar::mouse(const ui::MouseEvent& e) {
    using Kind = ui::MouseEvent::Kind;
    const int h = e.kind == Kind::Leave ? 0 : hit(e.x, e.y);
    if (h != hover_) {
        hover_ = h;
        invalidate();
        ui::hideTip();
        for (const auto& b : buttons())
            if (b.id == h && !b.tip.empty()) {
                POINT p{px(b.rect.x), px(b.rect.y + b.rect.h + 4)};
                ClientToScreen(hwnd(), &p);
                ui::showTip(hwnd(), p, b.tip, {.above = false});
            }
    }
    if ((e.kind == Kind::Down || e.kind == Kind::DoubleClick) && e.button == ui::MouseEvent::Button::Left) {
        if (host_.activated) host_.activated();
        if (h) {
            ui::hideTip();
            press(h);
        } else {
            find_.focusInput();
        }
    }
}

}  // namespace editor
