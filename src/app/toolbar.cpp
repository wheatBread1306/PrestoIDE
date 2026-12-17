#include <algorithm>
#include <cmath>

#include "app/chrome.h"
#include "core/i18n.h"

namespace app {

namespace theme = ui::theme;

namespace {
constexpr float kButton = 30, kGap = 4;
constexpr UINT_PTR kTip = 1, kSpin = 2;
constexpr UINT kSpinIntervalMs = 30;
// 共通の Icon に無いもの (Segoe Fluent Icons / MDL2)
constexpr auto kStepInto = static_cast<ui::Icon>(0xE74B), kStepOut = static_cast<ui::Icon>(0xE74A);

// やり直す (0xE7A6) と重ならないよう、ステップオーバーは点の上を弧で跳び越える矢印を自前で描く
void drawStepOver(ui::Canvas& c, const ui::Rect& r, ui::Color color) {
    const float cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    c.circle(cx, cy + 4.5f, 2.0f, color);
    c.arc(cx, cy + 2.5f, 6.5f, 205.0f, 130.0f, color, 1.5f);
    const float ex = cx + 5.9f, ey = cy - 0.25f;
    c.line(ex, ey, ex - 3.5f, ey - 0.5f, color, 1.5f);
    c.line(ex, ey, ex + 0.3f, ey - 3.6f, color, 1.5f);
}

bool available(const Commands& commands, const std::string& id) {
    const Command* c = commands.find(id);
    return c && (!c->enabled || c->enabled());
}
}  // namespace

std::string Toolbar::ComboState::text() const {
    const auto it = std::ranges::find_if(items, [&](const Choice& x) { return x.selectable && x.id == selected; });
    if (it != items.end()) return it->text;
    return items.empty() ? core::tr("検出中…") : core::tr("選ぶ");
}

Toolbar::Toolbar(HWND parent, Commands& commands) : Widget(parent), commands_(commands) {}

void Toolbar::setFolder(const std::string& name, bool open) {
    folder_ = name;
    open_ = open;
    refresh();
}

void Toolbar::setChoices(Combo combo, std::vector<Choice> items, const std::string& selected) {
    combos_[static_cast<size_t>(combo)] = {std::move(items), selected};
    refresh();
}

bool Toolbar::choose(Combo c, const std::string& id) {
    ComboState& s = combos_[static_cast<size_t>(c)];
    const auto it = std::ranges::find_if(s.items, [&](const Choice& x) { return x.selectable && x.id == id; });
    if (it == s.items.end()) return false;
    s.selected = id;
    refresh();
    chosen(c, id);
    return true;
}

void Toolbar::setBusyCommand(const std::string& id, bool busy) {
    const bool changed = busy ? busy_.insert(id).second : busy_.erase(id) > 0;
    if (!changed) return;
    if (!busy_.empty() && !spinning_) {
        startTimer(kSpin, kSpinIntervalMs);
        spinning_ = true;
    } else if (busy_.empty() && spinning_) {
        stopTimer(kSpin);
        spinning_ = false;
    }
    invalidateCommand(id);
}

void Toolbar::setLayoutState(bool leftOpen, bool panelOpen) {
    if (leftOpen_ == leftOpen && panelOpen_ == panelOpen) return;
    leftOpen_ = leftOpen;
    panelOpen_ = panelOpen;
    refresh();
}

void Toolbar::invalidateCommand(const std::string& id) {
    for (const auto& item : items_)
        if (item.kind == Item::Kind::Button && item.command == id) invalidate(item.rect);
}

void Toolbar::refresh() {
    arrange();
    invalidate();
}

bool Toolbar::pressCommand(const std::string& id) {
    for (size_t i = 0; i < items_.size(); ++i) {
        const Item& item = items_[i];
        if ((item.kind == Item::Kind::Button || item.kind == Item::Kind::Folder) && item.command == id) {
            if (!available(commands_, id)) return false;
            press(i);
            return true;
        }
    }
    return false;
}

json::Value Toolbar::testState() const {
    auto list = json::Value::makeArray();
    for (const auto& item : items_) {
        const char* kind = item.kind == Item::Kind::Menu     ? "menu"
                           : item.kind == Item::Kind::Folder ? "folder"
                           : item.kind == Item::Kind::Combo  ? "combo"
                                                             : "button";
        const bool enabled = item.kind != Item::Kind::Button || available(commands_, item.command);
        const bool active = (item.command == "view.toggleTree" && leftOpen_) || (item.command == "panel.toggle" && panelOpen_);
        std::string text;
        if (item.kind == Item::Kind::Menu) {
            text = core::tr("メニュー");
        } else if (item.kind == Item::Kind::Folder || item.kind == Item::Kind::Combo) {
            text = item.text;
        } else if (const Command* c = commands_.find(item.command)) {
            text = c->title;
        }
        auto o = json::Value::makeObject();
        o.set("kind", kind).set("command", item.command).set("text", std::move(text)).set("enabled", enabled).set("active", active);
        list.push(std::move(o));
    }
    return list;
}

void Toolbar::arrange() {
    const float w = client().w, y = (theme::toolbarHeight - kButton) / 2;
    const auto wide = [](const std::string& s) { return std::ceil(ui::measureText(s)); };
    items_.clear();

    Item menu{Item::Kind::Menu, {}, {}, ui::Icon::Menu, theme::text, Combo::Config, {8, y, kButton, kButton}};
    Item folder{Item::Kind::Folder, "app.open", folder_, ui::Icon::Folder, theme::textDim, Combo::Config,
                {8 + kButton + kGap, y, std::min(wide(folder_) + 42, 240.0f), kButton}};
    if (!open_) {
        items_.push_back(std::move(menu));
        items_.push_back(std::move(folder));
        return;
    }

    std::vector<Item> nav;
    const auto navButton = [&](const char* id, ui::Icon icon) {
        nav.push_back({Item::Kind::Button, id, {}, icon, theme::text, Combo::Config, {0, y, kButton, kButton}});
    };
    navButton("edit.undo", ui::Icon::Undo);
    navButton("edit.redo", ui::Icon::Redo);
    navButton("go.back", ui::Icon::Back);
    navButton("go.forward", ui::Icon::Forward);

    std::vector<Item> middle;
    const auto button = [&](const char* id, ui::Icon icon, ui::Color color) {
        middle.push_back({Item::Kind::Button, id, {}, icon, color, Combo::Config, {0, y, kButton, kButton}});
    };
    for (const Combo c : {Combo::Config, Combo::Target}) {
        const std::string text = combos_[static_cast<size_t>(c)].text();
        middle.push_back({Item::Kind::Combo, {}, text, ui::Icon::None, theme::text, c, {0, y, std::clamp(wide(text) + 36, 70.0f, 200.0f), kButton}});
    }
    button("build.build", ui::Icon::Build, theme::textDim);
    button("build.run", ui::Icon::Play, theme::ok);
    button("debug.start", ui::Icon::Bug, theme::ok);
    const bool debugging = std::ranges::any_of(std::array{"debug.resume", "debug.pause", "debug.over"},
                                               [&](const char* id) { return available(commands_, id); });
    if (debugging) {
        button("debug.resume", ui::Icon::Play, theme::accent);
        button("debug.pause", ui::Icon::Pause, theme::text);
        button("debug.over", ui::Icon::None, theme::text);
        button("debug.into", kStepInto, theme::text);
        button("debug.out", kStepOut, theme::text);
    }
    button("build.stop", ui::Icon::Stop, theme::error);

    Item assembly{Item::Kind::Button, "asm.toggle", core::tr("アセンブリ"), ui::Icon::Code, theme::textDim, Combo::Config, {}};
    assembly.rect = {0, y, wide(assembly.text) + 40, kButton};
    Item browser{Item::Kind::Button, "browser.toggle", core::tr("ブラウザー"), ui::Icon::Globe, theme::textDim, Combo::Config, {}};
    browser.rect = {0, y, wide(browser.text) + 40, kButton};
    Item toggleLeft{Item::Kind::Button, "view.toggleTree", {}, leftOpen_ ? ui::Icon::PanelLeftActive : ui::Icon::PanelLeft,
                    leftOpen_ ? theme::text : theme::textDim, Combo::Config, {0, y, kButton, kButton}};
    Item togglePanel{Item::Kind::Button, "panel.toggle", {}, panelOpen_ ? ui::Icon::PanelBottomActive : ui::Icon::PanelBottom,
                     panelOpen_ ? theme::text : theme::textDim, Combo::Config, {0, y, kButton, kButton}};

    const auto middleWidth = [&] {
        float sum = 0;
        for (const auto& i : middle) sum += i.rect.w + kGap;
        return sum;
    };
    const auto rightWidth = [&] { return assembly.rect.w + kGap + browser.rect.w + 8 + kButton + kGap + kButton; };
    bool showNav = true;
    const auto navWidth = [&] { return showNav ? 8 + static_cast<float>(nav.size()) * kButton + static_cast<float>(nav.size() - 1) * kGap : 0.0f; };
    const auto leftEdge = [&] { return folder.rect.x + folder.rect.w + navWidth(); };
    // 狭いときは、元に戻す等の 4 つ → 構成の文字 → アセンブリとブラウザの文字 → フォルダ名の順に詰める
    const auto tooWide = [&] { return leftEdge() + 12 + middleWidth() + 12 + rightWidth() + 8 > w; };
    if (tooWide()) showNav = false;
    if (tooWide())
        for (auto& i : middle)
            if (i.kind == Item::Kind::Combo) i.rect.w = std::min(i.rect.w, 92.0f);
    if (tooWide()) {
        assembly.text.clear();
        assembly.rect.w = kButton;
        browser.text.clear();
        browser.rect.w = kButton;
    }
    if (tooWide()) folder.rect.w = std::max(kButton, folder.rect.w - (leftEdge() + 12 + middleWidth() + 12 + rightWidth() + 8 - w));
    togglePanel.rect.x = w - 8 - togglePanel.rect.w;
    toggleLeft.rect.x = togglePanel.rect.x - kGap - toggleLeft.rect.w;
    browser.rect.x = toggleLeft.rect.x - 8 - browser.rect.w;
    assembly.rect.x = browser.rect.x - kGap - assembly.rect.w;
    const float folderRight = folder.rect.x + folder.rect.w;
    const float left = leftEdge() + 12, right = assembly.rect.x - 12;
    float x = std::max(left, std::min((w - middleWidth()) / 2, right - middleWidth()));
    items_.push_back(std::move(menu));
    items_.push_back(std::move(folder));
    if (showNav) {
        float nx = folderRight + 8;
        for (auto& i : nav) {
            i.rect.x = nx;
            nx += i.rect.w + kGap;
            items_.push_back(std::move(i));
        }
    }
    for (auto& i : middle) {
        i.rect.x = x;
        x += i.rect.w + kGap;
        items_.push_back(std::move(i));
    }
    items_.push_back(std::move(assembly));
    items_.push_back(std::move(browser));
    items_.push_back(std::move(toggleLeft));
    items_.push_back(std::move(togglePanel));
}

int Toolbar::hit(float x, float y) const {
    for (size_t i = 0; i < items_.size(); ++i)
        if (items_[i].rect.contains(x, y)) return static_cast<int>(i);
    return -1;
}

void Toolbar::paint(ui::Canvas& c) {
    const ui::Rect r = client();
    c.fill(r, theme::panelBg);
    c.line(0, r.h - 0.5f, r.w, r.h - 0.5f, theme::border);
    for (size_t i = 0; i < items_.size(); ++i) {
        const Item& item = items_[i];
        const bool enabled = item.kind != Item::Kind::Button || available(commands_, item.command);
        const bool over = hover_ == static_cast<int>(i) && enabled;
        const bool active = enabled && ((item.command == "view.toggleTree" && leftOpen_) || (item.command == "panel.toggle" && panelOpen_));
        const ui::Color color = enabled ? item.color : theme::textDisabled;
        if (over) c.fill(item.rect, active ? theme::selectionInactive : theme::hover, 6);
        else if (active) c.fill(item.rect, theme::hover, 6);
        if (item.kind == Item::Kind::Combo) {
            if (!over) c.frame(item.rect.inset(0.5f, 0.5f), theme::border, 6);
            const bool empty = combos_[static_cast<size_t>(item.combo)].items.empty();
            c.text(item.text, {item.rect.x + 10, item.rect.y, item.rect.w - 30, item.rect.h}, empty ? theme::textDim : theme::text);
            c.icon(ui::Icon::ChevronDown, {item.rect.x + item.rect.w - 22, item.rect.y, 14, item.rect.h}, theme::textDim, 9);
            continue;
        }
        const bool hasText = !item.text.empty() && item.rect.w > kButton;
        if (item.kind == Item::Kind::Button && busy_.contains(item.command)) {
            const float angle = static_cast<float>(GetTickCount64() % 900) * (360.0f / 900.0f);
            c.arc(item.rect.x + kButton / 2, item.rect.y + item.rect.h / 2, 7.5f, angle, 270.0f, color, 2.0f);
        } else if (item.kind == Item::Kind::Button && item.command == "debug.over") {
            drawStepOver(c, {item.rect.x, item.rect.y, kButton, item.rect.h}, color);
        } else {
            c.icon(item.icon, {item.rect.x, item.rect.y, kButton, item.rect.h}, color, 15);
        }
        if (hasText)
            c.text(item.text, {item.rect.x + kButton, item.rect.y, item.rect.w - kButton - 6, item.rect.h}, enabled ? theme::text : theme::textDisabled,
                   item.kind == Item::Kind::Folder ? ui::Font::UiBold : ui::Font::Ui);
    }
}

void Toolbar::mouse(const ui::MouseEvent& e) {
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
        if (h >= 0 && h == from) press(static_cast<size_t>(h));
    }
}

void Toolbar::onTimer(UINT_PTR id) {
    if (id == kSpin) {
        if (busy_.empty()) {
            stopTimer(kSpin);
            spinning_ = false;
            return;
        }
        const HWND root = GetAncestor(hwnd(), GA_ROOT);
        if (!IsWindowVisible(hwnd()) || (root && (IsIconic(root) || !IsWindowVisible(root)))) return;
        for (const auto& item : items_)
            if (item.kind == Item::Kind::Button && busy_.contains(item.command)) invalidate(item.rect);
        return;
    }
    stopTimer(id);
    if (hover_ < 0 || static_cast<size_t>(hover_) >= items_.size()) return;
    const Item& item = items_[static_cast<size_t>(hover_)];
    std::string text = item.kind == Item::Kind::Menu    ? core::tr("メニュー")
                       : item.kind == Item::Kind::Combo ? (item.combo == Combo::Config ? core::tr("構成") : core::tr("ターゲット"))
                                                        : std::string();
    const std::string id2 = item.kind == Item::Kind::Combo ? (item.combo == Combo::Config ? "build.config" : "build.target") : item.command;
    if (!id2.empty()) {
        if (const Command* c = commands_.find(id2)) {
            text = c->title;
            if (!c->keys.empty()) text += " (" + c->keys.front() + ")";
        }
    }
    if (text.empty()) return;
    POINT p{px(item.rect.x), px(item.rect.y + item.rect.h + 6)};
    ClientToScreen(hwnd(), &p);
    ui::showTip(hwnd(), p, text, {.above = false});
}

void Toolbar::press(size_t index) {
    const Item item = items_[index];  // 動かした先で並べ直されてもよいように写す
    if (item.kind == Item::Kind::Menu) {
        POINT p{px(item.rect.x), px(item.rect.y + item.rect.h)};
        ClientToScreen(hwnd(), &p);
        menuRequested(p);
    } else if (item.kind == Item::Kind::Combo) {
        pickCombo(item.combo);
    } else {
        commands_.run(item.command);
    }
}

void Toolbar::pickCombo(Combo c) {
    const ComboState& s = combos_[static_cast<size_t>(c)];
    if (s.items.empty()) return;
    std::vector<ui::PickItem> list;
    ui::PickOptions options;
    options.placeholder = c == Combo::Config ? core::tr("構成の選択") : core::tr("ターゲットの選択");
    for (size_t i = 0; i < s.items.size(); ++i) {
        list.push_back({s.items[i].text, s.items[i].detail, {}, ui::Icon::None});
        if (s.items[i].selectable && s.items[i].id == s.selected) options.selected = static_cast<int>(i);
    }
    ui::pick(GetAncestor(hwnd(), GA_ROOT), std::move(list), std::move(options), [this, c, items = s.items](int i) {
        if (items[static_cast<size_t>(i)].selectable) choose(c, items[static_cast<size_t>(i)].id);
    });
}

}  // namespace app
