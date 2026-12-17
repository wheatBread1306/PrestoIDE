// 左端の縦アイコン列 (ActivityBar) と左のパネル (LeftHost)
#include <algorithm>
#include <cmath>
#include <utility>

#include "app/chrome.h"
#include "core/i18n.h"

namespace app {

namespace theme = ui::theme;

namespace {
constexpr float kButton = 36, kGap = 4, kTitle = 28;
constexpr UINT_PTR kTip = 1;
}  // namespace

// ---- ActivityBar ----

ActivityBar::ActivityBar(HWND parent, Commands& commands) : Widget(parent), commands_(commands) {
    items_ = {
        {"files", core::tr("エクスプローラー"), "view.tree", {}, ui::Icon::Folder, false, false, {}},
        {"search", core::tr("検索"), "panel.search", {}, ui::Icon::Search, false, false, {}},
        {"git", core::tr("ソース管理"), "panel.git", {}, ui::Icon::Git, false, false, {}},
        {"agents", core::tr("エージェント"), "agents.panel", {}, ui::Icon::Agents, false, false, {}},
        {"plugins", core::tr("プラグイン"), "plugin.panel", {}, ui::Icon::Plugin, false, false, {}},
        {"problems", core::tr("問題"), "panel.problems", {}, ui::Icon::Warning, true, false, {}},
        {"debug", core::tr("実行とデバッグ"), "panel.debug", {}, ui::Icon::Bug, true, false, {}},
        {"terminal", core::tr("ターミナル"), "terminal.focus", {}, ui::Icon::Terminal, true, false, {}},
    };
    arrange();
}

void ActivityBar::setActive(const std::string& leftId, const std::string& panelId) {
    bool changed = false;
    for (Item& item : items_) {
        bool on = false;
        if (item.id == "files" || item.id == "search" || item.id == "git" || item.id == "agents" || item.id == "plugins")
            on = leftId == item.id;
        else if (item.id == "terminal") on = panelId == "terminal";
        else on = panelId == item.id;
        if (item.active != on) {
            item.active = on;
            changed = true;
        }
    }
    if (changed) invalidate();
}

void ActivityBar::setBadge(const std::string& id, const std::string& badge) {
    for (Item& item : items_) {
        if (item.id != id) continue;
        if (item.badge == badge) return;
        item.badge = badge;
        invalidate();
        return;
    }
}

bool ActivityBar::has(const std::string& id) const {
    return std::ranges::any_of(items_, [&](const Item& i) { return i.id == id; });
}

bool ActivityBar::press(const std::string& id) {
    if (!has(id)) return false;
    pressed(id);
    return true;
}

void ActivityBar::arrange() {
    const ui::Rect r = client();
    const float x = (r.w - kButton) / 2;
    float y = 6;
    int bottomCount = 0;
    for (Item& item : items_) {
        if (item.bottom) {
            ++bottomCount;
            continue;
        }
        item.rect = {x, y, kButton, kButton};
        y += kButton + kGap;
    }
    const float bottomHeight = static_cast<float>(bottomCount) * kButton + static_cast<float>(std::max(bottomCount - 1, 0)) * kGap;
    float by = std::max(y + kGap, r.h - 6 - bottomHeight);
    for (Item& item : items_) {
        if (!item.bottom) continue;
        item.rect = {x, by, kButton, kButton};
        by += kButton + kGap;
    }
    invalidate();
}

int ActivityBar::hit(float x, float y) const {
    for (size_t i = 0; i < items_.size(); ++i)
        if (items_[i].rect.contains(x, y)) return static_cast<int>(i);
    return -1;
}

void ActivityBar::paint(ui::Canvas& c) {
    const ui::Rect r = client();
    c.fill(r, theme::panelBg);
    c.line(r.w - 0.5f, 0, r.w - 0.5f, r.h, theme::border);
    for (size_t i = 0; i < items_.size(); ++i) {
        const Item& item = items_[i];
        const bool over = hover_ == static_cast<int>(i);
        if (over) c.fill(item.rect, theme::hover, 6);
        if (item.active) c.fill({0, item.rect.y + 6, 2.5f, item.rect.h - 12}, theme::accent, 1);
        const ui::Color fg = item.active || over ? theme::text : theme::textDim;
        if (item.icon == ui::Icon::Git) {  // 枝分かれの絵 (丸 3 つと線)
            const float cx = item.rect.x + item.rect.w / 2, cy = item.rect.y + item.rect.h / 2;
            const float lx = cx - 4.0f, rx = cx + 4.5f, rad = 2.3f;
            c.line(lx, cy - 5.5f + rad, lx, cy + 5.5f - rad, fg, 1.6f);
            c.curve(rx, cy - 3.0f + rad, rx, cy + 2.5f, lx, cy + 0.5f, lx, cy + 5.5f - rad, fg, 1.6f);
            c.ring(lx, cy - 5.5f, rad, fg, 1.6f);
            c.ring(lx, cy + 5.5f, rad, fg, 1.6f);
            c.ring(rx, cy - 3.0f, rad, fg, 1.6f);
        } else {
            c.icon(item.icon, item.rect, fg, 17);
        }
        if (!item.badge.empty()) {
            const float bw = std::clamp(std::ceil(ui::measureText(item.badge, ui::Font::UiSmall)) + 8, 16.0f, 30.0f);
            const ui::Rect b{item.rect.x + item.rect.w - bw + 2, item.rect.y + item.rect.h - 15, bw, 15};
            c.fill(b, theme::accent, 7);
            c.text(item.badge, b, theme::text, ui::Font::UiSmall, ui::Align::Center);
        }
    }
}

void ActivityBar::mouse(const ui::MouseEvent& e) {
    using Kind = ui::MouseEvent::Kind;
    const int h = e.kind == Kind::Leave ? -1 : hit(e.x, e.y);
    if (h != hover_) {
        hover_ = h;
        ui::hideTip();
        stopTimer(kTip);
        if (h >= 0) startTimer(kTip, 500);
        invalidate();
    }
    if (e.button != ui::MouseEvent::Button::Left) return;
    if (e.kind == Kind::Down || e.kind == Kind::DoubleClick) {
        ui::hideTip();
        stopTimer(kTip);
        down_ = h;
    } else if (e.kind == Kind::Up) {
        const int from = std::exchange(down_, -1);
        if (h >= 0 && h == from) pressed(items_[static_cast<size_t>(h)].id);
    }
}

void ActivityBar::onTimer(UINT_PTR id) {
    stopTimer(id);
    if (hover_ < 0 || static_cast<size_t>(hover_) >= items_.size()) return;
    const Item& item = items_[static_cast<size_t>(hover_)];
    std::string text = item.title;
    if (const Command* c = commands_.find(item.command); c && !c->keys.empty()) text += " (" + c->keys.front() + ")";
    POINT p{px(item.rect.x + item.rect.w + 6), px(item.rect.y + 4)};
    ClientToScreen(hwnd(), &p);
    ui::showTip(hwnd(), p, text, {.above = false});
}

json::Value ActivityBar::testState() const {
    auto r = json::Value::makeArray();
    for (const Item& item : items_) {
        auto o = json::Value::makeObject();
        o.set("id", item.id).set("title", item.title).set("active", item.active);
        r.push(std::move(o));
    }
    return r;
}

// ---- LeftHost ----

LeftHost::Entry* LeftHost::find(const std::string& id) {
    const auto it = std::ranges::find_if(list_, [&](const Entry& e) { return e.panel.id == id; });
    return it == list_.end() ? nullptr : &*it;
}

const LeftHost::Entry* LeftHost::find(const std::string& id) const {
    const auto it = std::ranges::find_if(list_, [&](const Entry& e) { return e.panel.id == id; });
    return it == list_.end() ? nullptr : &*it;
}

bool LeftHost::has(const std::string& id) const { return find(id) != nullptr; }

void LeftHost::add(LeftPanel p) {
    const std::string id = p.id;
    const HWND child = p.hwnd;
    if (current_.empty()) current_ = id;
    if (child) ShowWindow(child, id == current_ ? SW_SHOWNA : SW_HIDE);
    if (Entry* e = find(id)) e->panel = std::move(p);
    else list_.push_back({std::move(p), {}});
    layout();
}

bool LeftHost::select(const std::string& id, bool focus) {
    Entry* e = find(id);
    if (!e) return false;
    current_ = id;
    layout();
    for (const auto& other : list_)
        if (other.panel.hwnd && other.panel.id != id) ShowWindow(other.panel.hwnd, SW_HIDE);
    if (e->panel.hwnd) ShowWindow(e->panel.hwnd, SW_SHOWNA);
    if (focus) focusCurrent();
    return true;
}

void LeftHost::setBadge(const std::string& id, const std::string& badge) {
    Entry* e = find(id);
    if (!e || e->badge == badge) return;
    e->badge = badge;
    invalidate();
}

void LeftHost::focusCurrent() {
    const Entry* e = find(current_);
    if (!e) return;
    if (const auto f = e->panel.focus) f();
    else if (e->panel.hwnd) SetFocus(e->panel.hwnd);
}

json::Value LeftHost::testState() const {
    auto r = json::Value::makeArray();
    for (const Entry& e : list_) {
        auto o = json::Value::makeObject();
        o.set("id", e.panel.id).set("title", e.panel.title).set("badge", e.badge);
        r.push(std::move(o));
    }
    return r;
}

void LeftHost::layout() {
    RECT rc{};
    GetClientRect(hwnd(), &rc);
    const int top = px(kTitle);
    if (const Entry* e = find(current_); e && e->panel.hwnd)
        SetWindowPos(e->panel.hwnd, nullptr, 0, top, rc.right, std::max<int>(rc.bottom - top, 0), SWP_NOZORDER | SWP_NOACTIVATE);
    invalidate();
}

void LeftHost::paint(ui::Canvas& c) {
    const ui::Rect r = client();
    c.fill(r, theme::panelBg);
    c.line(0, kTitle - 0.5f, r.w, kTitle - 0.5f, theme::border);
    const Entry* e = find(current_);
    if (!e) return;
    float right = r.w - 10;
    if (!e->badge.empty()) {
        const float bw = std::ceil(ui::measureText(e->badge, ui::Font::UiSmall)) + 1;
        c.text(e->badge, {right - bw, 0, bw, kTitle}, theme::textDim, ui::Font::UiSmall);
        right -= bw + 8;
    }
    if (right > 16) c.text(e->panel.title, {10, 0, right - 10, kTitle}, theme::textDim, ui::Font::UiSmall);
}

}  // namespace app
