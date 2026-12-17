#include <algorithm>
#include <cmath>

#include "app/chrome.h"
#include "core/i18n.h"

namespace app {

namespace theme = ui::theme;

namespace {
constexpr float kTabs = 36;
constexpr float kBtn = 26, kGap = 2, kSepW = 9;
constexpr UINT_PTR kTip = 1;

float badgeWidth(const std::string& badge) {
    if (badge.empty()) return 0;
    return std::max(std::ceil(ui::measureText(badge, ui::Font::UiSmall)) + 10.0f, 18.0f);
}
}  // namespace

PanelHost::PanelHost(HWND parent, Commands& commands) : Widget(parent), commands_(commands) {}

PanelHost::Entry* PanelHost::find(const std::string& id) {
    const auto it = std::ranges::find_if(list_, [&](const Entry& e) { return e.panel.id == id; });
    return it == list_.end() ? nullptr : &*it;
}

const PanelHost::Entry* PanelHost::find(const std::string& id) const {
    const auto it = std::ranges::find_if(list_, [&](const Entry& e) { return e.panel.id == id; });
    return it == list_.end() ? nullptr : &*it;
}

bool PanelHost::has(const std::string& id) const { return find(id) != nullptr; }

void PanelHost::add(Panel p) {
    const std::string id = p.id;
    const HWND child = p.hwnd;
    if (child) {
        RECT rc{};
        GetClientRect(hwnd(), &rc);
        const int top = px(kTabs), h = std::max<int>(rc.bottom - top, 0);
        if (rc.right > 0 && h > 0) SetWindowPos(child, nullptr, 0, top, rc.right, h, SWP_NOZORDER | SWP_NOACTIVATE);
        ShowWindow(child, id == current_ ? SW_SHOWNA : SW_HIDE);
    }
    if (Entry* e = find(id)) {  // 題だけ先に登録し、ウィンドウができてから登録し直してもよい
        e->panel = std::move(p);
    } else {
        Entry made;
        made.used = !p.hiddenUntilUsed;
        const auto at = std::ranges::upper_bound(list_, p.order, {}, [](const Entry& x) { return x.panel.order; });
        made.panel = std::move(p);
        list_.insert(at, std::move(made));
    }
    layout();
}

void PanelHost::remove(const std::string& id) {
    const auto it = std::ranges::find_if(list_, [&](const Entry& e) { return e.panel.id == id; });
    if (it == list_.end()) return;
    const bool hadFocus = focused();
    const size_t index = static_cast<size_t>(it - list_.begin());
    const int order = it->panel.order;
    if (it->panel.hwnd && IsWindow(it->panel.hwnd)) ShowWindow(it->panel.hwnd, SW_HIDE);
    list_.erase(it);
    hover_ = {};
    if (current_ == id) {
        current_.clear();
        // 同じ種類 (ほかのターミナル) があればそれへ。無ければパネルを閉じる
        const auto next = std::ranges::find_if(list_, [&](const Entry& e) { return e.used && e.panel.order == order; });
        if (next != list_.end()) {
            const size_t i = index < list_.size() && list_[index].panel.order == order ? index : static_cast<size_t>(next - list_.begin());
            select(std::string(list_[i].panel.id), hadFocus);
        } else {
            emptied();
        }
    }
    invalidate();
}

bool PanelHost::select(const std::string& id, bool focus) {
    Entry* e = find(id);
    if (!e) return false;
    e->used = true;
    current_ = id;
    layout();
    for (const auto& other : list_)
        if (other.panel.hwnd && other.panel.id != id) ShowWindow(other.panel.hwnd, SW_HIDE);
    if (e->panel.hwnd) ShowWindow(e->panel.hwnd, SW_SHOWNA);
    if (focus) focusCurrent();
    selected(id);
    return true;
}

void PanelHost::focusCurrent() {
    const Entry* e = find(current_);
    if (!e) return;
    if (const auto f = e->panel.focus) f();
    else if (e->panel.hwnd) SetFocus(e->panel.hwnd);
}

void PanelHost::step(int delta) {
    const auto tabs = shown();
    if (tabs.empty()) return;
    const auto it = std::ranges::find_if(tabs, [&](size_t i) { return list_[i].panel.id == current_; });
    const int n = static_cast<int>(tabs.size()), at = it == tabs.end() ? 0 : static_cast<int>(it - tabs.begin());
    select(std::string(list_[tabs[static_cast<size_t>((at + delta + n) % n)]].panel.id), true);
}

void PanelHost::setTitle(const std::string& id, const std::string& title, const std::string& badge) {
    Entry* e = find(id);
    if (!e || (e->panel.title == title && e->badge == badge)) return;
    e->panel.title = title;
    e->badge = badge;
    invalidate();
}

void PanelHost::setMaximized(bool maximized) {
    if (maximized_ == maximized) return;
    maximized_ = maximized;
    invalidate();
}

std::vector<size_t> PanelHost::shown() const {
    std::vector<size_t> r;
    for (size_t i = 0; i < list_.size(); ++i)
        if (list_[i].used) r.push_back(i);
    return r;
}

float PanelHost::width(const Entry& e) const {
    float w = std::min(std::ceil(ui::measureText(e.panel.title)), 160.0f) + 28.0f;
    if (!e.badge.empty()) w += badgeWidth(e.badge) + 6.0f;
    if (e.panel.close) w += 18.0f;
    return w;
}

ui::Rect PanelHost::actionRect(Hit::Part part) const {
    const float w = client().w;
    const float y = (kTabs - kBtn) / 2;
    const float closeX = w - 6.0f - kBtn;
    const float maxX = closeX - kGap - kBtn;
    const float moreX = maxX - kSepW - kBtn;
    const float addX = moreX - kGap - kBtn;
    switch (part) {
        case Hit::Part::Add: return {addX, y, kBtn, kBtn};
        case Hit::Part::More: return {moreX, y, kBtn, kBtn};
        case Hit::Part::Maximize: return {maxX, y, kBtn, kBtn};
        case Hit::Part::Close: return {closeX, y, kBtn, kBtn};
        default: return {};
    }
}

float PanelHost::actionsLeft() const { return std::max(actionRect(Hit::Part::Add).x - 6.0f, 0.0f); }

PanelHost::Hit PanelHost::hit(float x, float y) const {
    if (y < 0 || y >= kTabs) return {};
    for (const Hit::Part p : {Hit::Part::Close, Hit::Part::Maximize, Hit::Part::More, Hit::Part::Add})
        if (actionRect(p).contains(x, y)) return {p, 0};
    const float limit = actionsLeft();
    if (x >= limit) return {};
    float at = 4.0f;
    for (const size_t i : shown()) {
        const float tab = width(list_[i]);
        if (x >= at && x < std::min(at + tab, limit))
            return {list_[i].panel.close && x >= at + tab - 24.0f ? Hit::Part::TabClose : Hit::Part::Tab, i};
        at += tab;
    }
    return {};
}

void PanelHost::layout() {
    RECT rc{};
    GetClientRect(hwnd(), &rc);
    const int top = px(kTabs);
    if (const Entry* e = find(current_); e && e->panel.hwnd)
        SetWindowPos(e->panel.hwnd, nullptr, 0, top, rc.right, std::max<int>(rc.bottom - top, 0), SWP_NOZORDER | SWP_NOACTIVATE);
    invalidate();
}

void PanelHost::paint(ui::Canvas& c) {
    const ui::Rect r = client();
    c.fill(r, theme::panelBg);
    c.line(0, kTabs - 0.5f, r.w, kTabs - 0.5f, theme::border);
    const float limit = actionsLeft();
    c.pushClip({0, 0, limit, kTabs});
    const auto tabs = shown();
    float x = 4.0f;
    for (size_t idx = 0; idx < tabs.size(); ++idx) {
        const size_t i = tabs[idx];
        const Entry& e = list_[i];
        const float w = width(e);
        const bool front = e.panel.id == current_;
        const bool nextFront = idx + 1 < tabs.size() && list_[tabs[idx + 1]].panel.id == current_;
        const bool over = hover_.index == i && (hover_.part == Hit::Part::Tab || hover_.part == Hit::Part::TabClose);
        if (front) {
            c.fill({x, 2.0f, w, kTabs - 2.0f}, theme::panelTabActive);
            c.line(x, 2.5f, x + w, 2.5f, theme::border);
            c.line(x + 0.5f, 2.0f, x + 0.5f, kTabs, theme::border);
            c.line(x + w - 0.5f, 2.0f, x + w - 0.5f, kTabs, theme::border);
            c.fill({x + 1.0f, kTabs - 2.0f, std::max(w - 2.0f, 0.0f), 2.0f}, theme::accent);
        } else if (over) {
            c.fill({x + 1.0f, 3.0f, std::max(w - 2.0f, 0.0f), kTabs - 6.0f}, theme::hover, 4);
        }
        const float textW = std::min(std::ceil(ui::measureText(e.panel.title)), 160.0f) + 1.0f;
        c.text(e.panel.title, {x + 14.0f, 0, textW, kTabs}, front ? theme::text : theme::tabTextInactive);
        if (!e.badge.empty()) {
            const float bw = badgeWidth(e.badge);
            const ui::Rect b{x + 14.0f + textW + 6.0f, (kTabs - 18.0f) / 2, bw, 18.0f};
            c.fill(b, theme::selectionInactive, 9.0f);
            c.text(e.badge, b, theme::text, ui::Font::UiSmall, ui::Align::Center);
        }
        if (e.panel.close)
            c.icon(ui::Icon::Close, {x + w - 22.0f, 0, 14.0f, kTabs}, hover_ == Hit{Hit::Part::TabClose, i} ? theme::text : theme::textDim, 9);
        if (!front && !nextFront && idx + 1 < tabs.size())
            c.line(x + w - 0.5f, 9.0f, x + w - 0.5f, kTabs - 9.0f, theme::border);
        x += w;
    }
    c.popClip();

    const ui::Rect add = actionRect(Hit::Part::Add);
    const ui::Rect more = actionRect(Hit::Part::More);
    const ui::Rect maximize = actionRect(Hit::Part::Maximize);
    const ui::Rect close = actionRect(Hit::Part::Close);
    const auto drawBtn = [&](Hit::Part part, const ui::Rect& box, ui::Icon icon, ui::Color fg, float size) {
        if (hover_.part == part) c.fill(box, theme::hover, 4);
        c.icon(icon, box, hover_.part == part ? theme::text : fg, size);
    };
    drawBtn(Hit::Part::Add, add, ui::Icon::Add, commands_.find("terminal.new") ? theme::textDim : theme::textDisabled, 12);
    drawBtn(Hit::Part::More, more, ui::Icon::More, theme::textDim, 13);
    const float sepX = maximize.x - kSepW / 2;
    c.line(sepX, 9.0f, sepX, kTabs - 9.0f, theme::border);
    drawBtn(Hit::Part::Maximize, maximize, maximized_ ? ui::Icon::ChevronDown : ui::Icon::ChevronUp, theme::textDim, 11);
    drawBtn(Hit::Part::Close, close, ui::Icon::Close, theme::textDim, 11);
}

std::vector<ui::MenuItem> PanelHost::moreMenuItems() {
    std::vector<ui::MenuItem> items;
    const float limit = actionsLeft();
    float x = 4.0f;
    for (const size_t i : shown()) {
        const Entry& e = list_[i];
        const float w = width(e);
        if (x + w > limit) {
            std::string label = e.panel.title;
            if (!e.badge.empty()) label += " (" + e.badge + ")";
            const std::string id = e.panel.id;
            items.push_back({std::move(label), [this, id] { select(id, true); }, true, id == current_});
        }
        x += w;
    }
    if (!items.empty()) items.push_back({"", {}});
    if (const Entry* cur = find(current_); cur && cur->panel.menu) {
        auto extra = cur->panel.menu();
        if (!extra.empty()) {
            for (auto& m : extra) items.push_back(std::move(m));
            items.push_back({"", {}});
        }
    }
    items.push_back({maximized_ ? core::tr("パネルを元に戻す") : core::tr("パネルの最大化"), [this] { commands_.run("panel.maximize"); }, true});
    items.push_back({core::tr("パネルを非表示にする"), [this] { closeRequested(); }, true});
    return items;
}

void PanelHost::showMoreMenu() {
    const auto items = moreMenuItems();
    const ui::Rect more = actionRect(Hit::Part::More);
    POINT p{px(more.x), px(more.y + more.h)};
    ClientToScreen(hwnd(), &p);
    ui::popupMenu(GetAncestor(hwnd(), GA_ROOT), p, items);
}

void PanelHost::showTabMenu(size_t index, POINT screen) {
    if (index >= list_.size()) return;
    std::vector<ui::MenuItem> items;
    if (const auto close = list_[index].panel.close) {
        items.push_back({core::tr("閉じる"), [close] { close(); }, true});
        items.push_back({"", {}});
    }
    items.push_back({maximized_ ? core::tr("パネルを元に戻す") : core::tr("パネルの最大化"), [this] { commands_.run("panel.maximize"); }, true});
    items.push_back({core::tr("パネルを非表示にする"), [this] { closeRequested(); }, true});
    ui::popupMenu(GetAncestor(hwnd(), GA_ROOT), screen, items);
}

void PanelHost::mouse(const ui::MouseEvent& e) {
    using Kind = ui::MouseEvent::Kind;
    using Button = ui::MouseEvent::Button;
    const Hit h = e.kind == Kind::Leave ? Hit{} : hit(e.x, e.y);
    if (h != hover_) {
        hover_ = h;
        ui::hideTip();
        stopTimer(kTip);
        if (h.part == Hit::Part::Add || h.part == Hit::Part::More || h.part == Hit::Part::Maximize || h.part == Hit::Part::Close)
            startTimer(kTip, 500);
        invalidate();
    }
    if (e.kind == Kind::Down || e.kind == Kind::DoubleClick) {
        ui::hideTip();
        stopTimer(kTip);
    }
    const bool tab = h.part == Hit::Part::Tab || h.part == Hit::Part::TabClose;
    if (e.kind == Kind::Down && e.button == Button::Left && h.part == Hit::Part::Tab) {
        select(std::string(list_[h.index].panel.id), true);
    } else if (e.kind == Kind::DoubleClick && e.button == Button::Left && h.part == Hit::Part::None && e.y >= 0 && e.y < kTabs) {
        commands_.run("panel.maximize");
    } else if (e.kind == Kind::Up && tab && (e.button == Button::Middle || (e.button == Button::Left && h.part == Hit::Part::TabClose))) {
        if (const auto close = list_[h.index].panel.close) close();
    } else if (e.kind == Kind::Up && tab && e.button == Button::Right) {
        POINT p{px(e.x), px(e.y)};
        ClientToScreen(hwnd(), &p);
        showTabMenu(h.index, p);
    } else if (e.kind == Kind::Up && e.button == Button::Left && h.part == Hit::Part::Add) {
        commands_.run("terminal.new");
    } else if (e.kind == Kind::Up && e.button == Button::Left && h.part == Hit::Part::More) {
        showMoreMenu();
    } else if (e.kind == Kind::Up && e.button == Button::Left && h.part == Hit::Part::Maximize) {
        commands_.run("panel.maximize");
    } else if (e.kind == Kind::Up && e.button == Button::Left && h.part == Hit::Part::Close) {
        closeRequested();
    }
}

void PanelHost::onTimer(UINT_PTR id) {
    stopTimer(id);
    std::string text;
    const auto cmdTip = [&](const char* cmdId, const char* fallback) {
        if (const Command* c = commands_.find(cmdId))
            return c->keys.empty() ? c->title : c->title + " (" + c->keys.front() + ")";
        return std::string(fallback);
    };
    switch (hover_.part) {
        case Hit::Part::Add: text = cmdTip("terminal.new", core::tr("新しいターミナル")); break;
        case Hit::Part::More: text = core::tr("その他の操作..."); break;
        case Hit::Part::Maximize: text = maximized_ ? core::tr("パネル サイズを元に戻す") : core::tr("パネル サイズを最大化する"); break;
        case Hit::Part::Close: text = cmdTip("panel.hide", core::tr("パネルを非表示にする")); break;
        default: return;
    }
    const ui::Rect box = actionRect(hover_.part);
    POINT p{px(box.x), px(box.y - 6)};
    ClientToScreen(hwnd(), &p);
    ui::showTip(hwnd(), p, text, {.above = true});
}

json::Value PanelHost::testState() const {
    auto r = json::Value::makeArray();
    for (const size_t i : shown()) {
        auto o = json::Value::makeObject();
        o.set("id", list_[i].panel.id).set("title", list_[i].panel.title).set("badge", list_[i].badge);
        r.push(std::move(o));
    }
    return r;
}

}  // namespace app
