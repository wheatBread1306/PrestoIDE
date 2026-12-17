// ウィンドウの骨組みを作る自前描画の部品: 上の帯、左のアイコン列、左、下のパネル、右、状態表示、最初の画面
#pragma once
#include <array>
#include <filesystem>
#include <set>

#include "app/shell.h"
#include "ui/controls.h"

namespace app {

class Toolbar : public ui::Widget {
public:
    Toolbar(HWND parent, Commands& commands);
    void setFolder(const std::string& name, bool open);  // open が false (最初の画面) なら、ほかのボタンを出さない
    void setChoices(Combo combo, std::vector<Choice> items, const std::string& selected);
    const std::vector<Choice>& choices(Combo c) const { return combos_[static_cast<size_t>(c)].items; }
    const std::string& selected(Combo c) const { return combos_[static_cast<size_t>(c)].selected; }
    bool choose(Combo c, const std::string& id);  // 無ければ false
    void setBusyCommand(const std::string& id, bool busy);
    void setLayoutState(bool leftOpen, bool panelOpen);
    const std::set<std::string>& busyCommands() const { return busy_; }
    bool pressCommand(const std::string& id);  // 見えていて有効なら押す (テスト用)
    json::Value testState() const;
    void refresh();
    ui::Signal<Combo, std::string> chosen;
    ui::Signal<POINT> menuRequested;

protected:
    void paint(ui::Canvas& c) override;
    void layout() override { refresh(); }
    void mouse(const ui::MouseEvent& e) override;
    void onTimer(UINT_PTR id) override;

private:
    struct ComboState {
        std::vector<Choice> items;
        std::string selected;
        std::string text() const;
    };
    struct Item {
        enum class Kind { Menu, Folder, Combo, Button } kind = Kind::Button;
        std::string command, text;  // Button と Folder は押すと command を動かす
        ui::Icon icon = ui::Icon::None;
        ui::Color color;
        Combo combo = Combo::Config;
        ui::Rect rect{};
    };
    void arrange();
    void press(size_t index);
    void pickCombo(Combo c);
    void invalidateCommand(const std::string& id);
    int hit(float x, float y) const;

    Commands& commands_;
    std::string folder_;
    bool open_ = false, leftOpen_ = false, panelOpen_ = false;
    std::array<ComboState, 2> combos_;
    std::vector<Item> items_;
    std::set<std::string> busy_;
    bool spinning_ = false;
    int hover_ = -1, down_ = -1;
};

// タブの列の下に、選ばれたパネルのウィンドウを敷く
class PanelHost : public ui::Widget {
public:
    PanelHost(HWND parent, Commands& commands);
    void add(Panel p);
    void remove(const std::string& id);
    bool select(const std::string& id, bool focus);  // 無ければ false
    void setTitle(const std::string& id, const std::string& title, const std::string& badge);
    void setMaximized(bool maximized);
    const std::string& current() const { return current_; }
    bool has(const std::string& id) const;
    void focusCurrent();
    void step(int delta);
    std::vector<ui::MenuItem> moreMenuItems();
    json::Value testState() const;
    ui::Signal<> closeRequested, emptied;
    ui::Signal<std::string> selected;

protected:
    void paint(ui::Canvas& c) override;
    void layout() override;
    void mouse(const ui::MouseEvent& e) override;
    void onTimer(UINT_PTR id) override;

private:
    struct Entry {
        Panel panel;
        std::string badge;
        bool used = false;
    };
    struct Hit {
        enum class Part { None, Tab, TabClose, Add, More, Maximize, Close } part = Part::None;
        size_t index = 0;
        bool operator==(const Hit&) const = default;
    };
    Entry* find(const std::string& id);
    const Entry* find(const std::string& id) const;
    std::vector<size_t> shown() const;
    float width(const Entry& e) const;
    float actionsLeft() const;
    ui::Rect actionRect(Hit::Part part) const;
    Hit hit(float x, float y) const;
    void showMoreMenu();
    void showTabMenu(size_t index, POINT screen);

    Commands& commands_;
    std::vector<Entry> list_;
    std::string current_;
    Hit hover_;
    bool maximized_ = false;
};

// 左端の縦アイコン列。上側が左パネル、下側がボトムパネル
class ActivityBar : public ui::Widget {
public:
    ActivityBar(HWND parent, Commands& commands);
    void setActive(const std::string& leftId, const std::string& panelId);
    void setBadge(const std::string& id, const std::string& badge);
    bool has(const std::string& id) const;
    bool press(const std::string& id);  // 無ければ false
    json::Value testState() const;
    ui::Signal<std::string> pressed;

protected:
    void paint(ui::Canvas& c) override;
    void layout() override { arrange(); }
    void mouse(const ui::MouseEvent& e) override;
    void onTimer(UINT_PTR id) override;

private:
    struct Item {
        std::string id, title, command, badge;
        ui::Icon icon = ui::Icon::None;
        bool bottom = false;
        bool active = false;
        ui::Rect rect{};
    };
    void arrange();
    int hit(float x, float y) const;

    Commands& commands_;
    std::vector<Item> items_;
    int hover_ = -1, down_ = -1;
};

// 左のパネル。登録された 1 つだけを見せる。上に小さい題の行を出す
class LeftHost : public ui::Widget {
public:
    explicit LeftHost(HWND parent) : Widget(parent) {}
    void add(LeftPanel p);
    bool select(const std::string& id, bool focus);  // 無ければ false
    void setBadge(const std::string& id, const std::string& badge);
    const std::string& current() const { return current_; }
    bool has(const std::string& id) const;
    void focusCurrent();
    json::Value testState() const;

protected:
    void paint(ui::Canvas& c) override;
    void layout() override;

private:
    struct Entry {
        LeftPanel panel;
        std::string badge;
    };
    Entry* find(const std::string& id);
    const Entry* find(const std::string& id) const;

    std::vector<Entry> list_;
    std::string current_;
};

class StatusBar : public ui::Widget {
public:
    StatusBar(HWND parent, Commands& commands) : Widget(parent), commands_(commands) {}
    void set(StatusSlot slot, const std::string& text, ui::Color color, std::string command = {});
    void setProblems(int errors, int warnings);
    void setDocument(const std::string& position, const std::string& encoding, const std::string& eol);
    json::Value testState() const;

protected:
    void paint(ui::Canvas& c) override;
    void mouse(const ui::MouseEvent& e) override;
    HCURSOR cursor(float x, float y) override;

private:
    struct Slot {
        std::string text;
        ui::Color color;
        std::string command;
        ui::Rect rect{};
    };
    std::string commandAt(float x, float y) const;
    Commands& commands_;
    std::array<Slot, 5> slots_;
    int errors_ = 0, warnings_ = 0;
    std::string position_, encoding_, eol_;
    ui::Rect problemsRect_, positionRect_, gitRect_;
};

class Welcome : public ui::Widget {
public:
    Welcome(HWND parent, std::vector<std::filesystem::path> recent);
    json::Value testState() const;
    std::function<void()> newProject, openFolder, openFile, openRecent;
    std::function<void(std::filesystem::path)> open;

protected:
    void paint(ui::Canvas& c) override;
    void mouse(const ui::MouseEvent& e) override;
    HCURSOR cursor(float x, float y) override;

private:
    struct Layout {
        float x = 0, w = 0;
        float titleY = 0, subtitleY = 0;
        float startHeadingY = 0, startFirstY = 0;
        float recentHeadingY = 0, recentFirstY = 0;
    };
    Layout metrics() const;
    ui::Rect rowRect(int index) const;  // 0..2 は開始の項目、3 から最近のもの、最後が「その他…」
    int moreIndex() const;
    int hit(float x, float y) const;
    std::vector<std::filesystem::path> recent_;
    int hover_ = -1;
};

}  // namespace app
