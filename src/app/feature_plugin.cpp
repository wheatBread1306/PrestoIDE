// プラグインの読み込み・起動・JSON-RPC 通信・タブ埋め込み
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "app/ai_service.h"
#include "app/build_service.h"
#include "app/features.h"
#include "app/new_project.h"
#include "app/plugin_decorations.h"
#include "app/line_splitter.h"
#include "app/plugin_manifest.h"
#include "app/plugin_service.h"
#include "app/plugin_tab.h"
#include "app/plugin_targets.h"
#include "app/project_template.h"
#include "core/files.h"
#include "core/i18n.h"
#include "core/json.h"
#include "core/process.h"
#include "core/text.h"
#include "mcp/server.h"
#include "ui/controls.h"
#include "ui/theme.h"

namespace app {

namespace fs = std::filesystem;
namespace theme = ui::theme;

namespace {

constexpr size_t kMaxStderrLines = 200;
constexpr int kSdkHeaderResourceId = 102;
constexpr float kPad = 8.0f;
constexpr float kTitleH = 28.0f;
constexpr float kActionBarH = 28.0f;

bool isBundledPluginDir(const fs::path& pluginDir) {
    const fs::path bundled = bundledPluginsDir();
    if (bundled.empty() || pluginDir.empty()) return false;
    if (core::samePath(pluginDir.parent_path(), bundled)) return true;
    const std::wstring base = core::pathKey(bundled);
    const std::wstring target = core::pathKey(pluginDir);
    if (base.empty() || target.size() <= base.size()) return false;
    return target.starts_with(base) && (base.back() == L'\\' || target[base.size()] == L'\\');
}

struct PluginRow {
    std::string pluginName;
    std::string commandId;  // 空ならプラグインの行 (depth 0)、非空ならコマンドの行 (depth 1)
    int depth = 0;
    bool running = false;
    bool hasCommands = false;
    ui::Row::Expand expand = ui::Row::Expand::None;  // プラグインの行だけ。コマンドの行を畳む・開く三角
    ui::Icon icon = ui::Icon::None;
    ui::Color iconColor = theme::textDim;
    std::string text;
    std::string detail;
};

class PluginsPanel final : public ui::Widget {
public:
    explicit PluginsPanel(HWND parent) : Widget(parent, {.focusable = true}) {}

    std::function<void()> onNew;
    std::function<void()> onOpenPluginsFolder;
    std::function<void()> onReload;
    std::function<void(const std::string& pluginName, const std::string& cmdId)> onRun;
    std::function<void(const std::string& pluginName)> onStop;
    std::function<void(const std::string& pluginName)> onOutput;
    std::function<void(const std::string& pluginName)> onFolder;
    std::function<void(const std::string& pluginName, const std::string& cmdId, POINT screen)> onContextMenu;

    void setRows(size_t pluginCount, std::vector<PluginRow> rows) {
        pluginCount_ = pluginCount;
        all_ = std::move(rows);
        rebuildVisible();

        int selIdx = findRowIndex(selectedPluginName_, selectedCommandId_);
        if (selIdx < 0 && !selectedPluginName_.empty()) {
            selIdx = findRowIndex(selectedPluginName_, "");
            if (selIdx >= 0) selectedCommandId_.clear();
        }
        if (selIdx < 0) {
            selectedPluginName_.clear();
            selectedCommandId_.clear();
        }

        ensureList();
        refreshRows(selIdx);
        invalidate();
    }

    bool selectByKey(const std::string& pluginName, const std::string& cmdId) {
        if (!cmdId.empty() && collapsed_.erase(pluginName) > 0) rebuildVisible();  // 畳んだ中の行は、開いてから選ぶ
        const int idx = findRowIndex(pluginName, cmdId);
        if (idx < 0) return false;
        selectedPluginName_ = pluginName;
        selectedCommandId_ = cmdId;
        ensureList();
        list_->select(idx, false);
        invalidate();
        return true;
    }

    bool pressButton(const std::string& id) {
        Btn b = Btn::None;
        if (id == "run") b = Btn::Run;
        else if (id == "stop") b = Btn::Stop;
        else if (id == "output") b = Btn::Output;
        else if (id == "folder") b = Btn::Folder;
        else if (id == "new") b = Btn::New;
        else if (id == "reload") b = Btn::Reload;
        if (b == Btn::None || !isButtonEnabled(b)) return false;
        trigger(b);
        return true;
    }

    void focusList() {
        ensureList();
        if (list_) list_->focus();
        else focus();
    }

    const std::vector<PluginRow>& rows() const { return rows_; }
    const std::string& selectedPluginName() const { return selectedPluginName_; }
    const std::string& selectedCommandId() const { return selectedCommandId_; }

protected:
    void layout() override {
        ensureList();
        const ui::Rect r = client();
        const float top = kTitleH + kActionBarH + 1.0f;
        if (list_) {
            list_->setBounds({0, px(top), px(r.w), std::max(px(r.h), px(top))});
        }
        invalidate();
    }

    void paint(ui::Canvas& c) override {
        const ui::Rect r = client();
        c.fill(r, theme::panelBg);

        // 1 行目: プラグインの数 + 「+」「フォルダー」「再読み込み」
        c.text(core::trf("{} 個のプラグイン", pluginCount_), {kPad, 0.0f, std::max(r.w - 84.0f, 0.0f), kTitleH}, theme::textDim);
        drawHeaderButton(c, Btn::New, newBtnRect(r.w), ui::Icon::Add, true);
        drawHeaderButton(c, Btn::OpenPluginsFolder, headerFolderBtnRect(r.w), ui::Icon::Folder, true);
        drawHeaderButton(c, Btn::Reload, reloadBtnRect(r.w), ui::Icon::Refresh, true);

        // 2 行目: 操作ボタン
        const PluginRow* sel = selectedRow();
        const bool hasSel = sel != nullptr;
        const bool canRun = hasSel && (!sel->commandId.empty() || sel->hasCommands);
        const bool canStop = hasSel && sel->running;
        const auto barRects = actionButtonRects(r.w);
        drawActionButton(c, Btn::Run, barRects[0], core::tr("実行"), canRun);
        drawActionButton(c, Btn::Stop, barRects[1], core::tr("停止"), canStop);
        drawActionButton(c, Btn::Output, barRects[2], core::tr("出力"), hasSel);
        drawActionButton(c, Btn::Folder, barRects[3], core::tr("フォルダー"), hasSel);

        c.line(0.0f, kTitleH + kActionBarH + 0.5f, r.w, kTitleH + kActionBarH + 0.5f, theme::border);
    }

    void mouse(const ui::MouseEvent& e) override {
        using Kind = ui::MouseEvent::Kind;
        using Button = ui::MouseEvent::Button;
        const Btn h = e.kind == Kind::Leave ? Btn::None : hitButton(e.x, e.y);
        if (h != hover_) {
            hover_ = h;
            invalidate();
        }
        if (e.kind == Kind::Down && e.button == Button::Left) {
            pressed_ = h;
        } else if (e.kind == Kind::Up && e.button == Button::Left) {
            const Btn down = std::exchange(pressed_, Btn::None);
            if (h != Btn::None && (down == h || down == Btn::None) && isButtonEnabled(h)) trigger(h);
        }
    }

    bool message(UINT m, WPARAM w, LPARAM l, LRESULT& out) override {
        if (m == WM_SHOWWINDOW && w == TRUE) ensureList();
        return Widget::message(m, w, l, out);
    }

private:
    enum class Btn { None, New, OpenPluginsFolder, Reload, Run, Stop, Output, Folder };

    void ensureList() {
        if (list_) return;
        list_ = std::make_unique<ui::ListView>(hwnd());
        list_->setEmptyText(core::tr("プラグインはありません。\n「+」から作成します"));
        list_->selectionChanged.connect([this](int idx) {
            if (idx < 0 || static_cast<size_t>(idx) >= rows_.size()) return;
            const auto& row = rows_[static_cast<size_t>(idx)];
            selectedPluginName_ = row.pluginName;
            selectedCommandId_ = row.commandId;
            invalidate();
        });
        list_->activated.connect([this](int idx) {
            if (idx < 0 || static_cast<size_t>(idx) >= rows_.size()) return;
            const PluginRow row = rows_[static_cast<size_t>(idx)];  // onRun が rows_ を入れ替えるので写す
            selectedPluginName_ = row.pluginName;
            selectedCommandId_ = row.commandId;
            invalidate();
            if ((!row.commandId.empty() || row.hasCommands) && onRun) {
                onRun(row.pluginName, row.commandId);
            }
        });
        list_->toggled.connect([this](int idx, bool open) {
            if (idx < 0 || static_cast<size_t>(idx) >= rows_.size()) return;
            const std::string name = rows_[static_cast<size_t>(idx)].pluginName;
            if (open) collapsed_.erase(name);
            else collapsed_.insert(name);
            if (!open && selectedPluginName_ == name) selectedCommandId_.clear();  // 隠れる行を選んだままにしない
            rebuildVisible();
            refreshRows(findRowIndex(selectedPluginName_, selectedCommandId_));
            invalidate();
        });
        list_->contextMenu.connect([this](int idx, POINT screen) {
            if (idx < 0 || static_cast<size_t>(idx) >= rows_.size()) return;
            const auto& row = rows_[static_cast<size_t>(idx)];
            selectedPluginName_ = row.pluginName;
            selectedCommandId_ = row.commandId;
            list_->select(idx, false);
            invalidate();
            if (onContextMenu) onContextMenu(selectedPluginName_, selectedCommandId_, screen);
        });
        refreshRows(findRowIndex(selectedPluginName_, selectedCommandId_));
        layout();
    }

    // 畳んだプラグインのコマンドの行を除いた一覧を、rows_ に作る
    void rebuildVisible() {
        rows_.clear();
        for (const auto& row : all_) {
            const bool collapsed = collapsed_.contains(row.pluginName);
            if (!row.commandId.empty()) {
                if (!collapsed) rows_.push_back(row);
                continue;
            }
            rows_.push_back(row);
            rows_.back().expand = !row.hasCommands ? ui::Row::Expand::None : collapsed ? ui::Row::Expand::Closed : ui::Row::Expand::Open;
        }
    }

    void refreshRows(int selIdx) {
        if (!list_) return;
        list_->setRows(static_cast<int>(rows_.size()), [this](int i) { return makeRow(i); });
        list_->select(selIdx, false);
    }

    ui::Row makeRow(int i) const {
        const PluginRow& src = rows_[static_cast<size_t>(i)];
        ui::Row r;
        r.depth = src.depth;
        r.expand = src.expand;
        r.icon = src.icon;
        r.iconColor = src.iconColor;
        r.text = src.text;
        r.detail = src.detail;
        return r;
    }

    int findRowIndex(const std::string& pluginName, const std::string& cmdId) const {
        if (pluginName.empty()) return -1;
        for (size_t i = 0; i < rows_.size(); ++i) {
            if (rows_[i].pluginName == pluginName && rows_[i].commandId == cmdId) {
                return static_cast<int>(i);
            }
        }
        return -1;
    }

    const PluginRow* selectedRow() const {
        const int idx = findRowIndex(selectedPluginName_, selectedCommandId_);
        return idx < 0 ? nullptr : &rows_[static_cast<size_t>(idx)];
    }

    bool isButtonEnabled(Btn b) const {
        const PluginRow* sel = selectedRow();
        switch (b) {
            case Btn::New:
            case Btn::OpenPluginsFolder:
            case Btn::Reload:
                return true;
            case Btn::Run:
                return sel != nullptr && (!sel->commandId.empty() || sel->hasCommands);
            case Btn::Stop:
                return sel != nullptr && sel->running;
            case Btn::Output:
            case Btn::Folder:
                return sel != nullptr;
            case Btn::None:
                return false;
        }
        return false;
    }

    static ui::Rect newBtnRect(float w) { return {std::max(w - 76.0f, 0.0f), 3.0f, 22.0f, 22.0f}; }
    static ui::Rect headerFolderBtnRect(float w) { return {std::max(w - 52.0f, 0.0f), 3.0f, 22.0f, 22.0f}; }
    static ui::Rect reloadBtnRect(float w) { return {std::max(w - 28.0f, 0.0f), 3.0f, 22.0f, 22.0f}; }

    static std::array<ui::Rect, 4> actionButtonRects(float w) {
        const float avail = std::max(w - kPad * 2.0f - 12.0f, 0.0f);
        const float bw = avail / 4.0f;
        const float y = kTitleH + 2.0f;
        const float h = kActionBarH - 6.0f;
        return {
            ui::Rect{kPad, y, bw, h},
            ui::Rect{kPad + (bw + 4.0f) * 1.0f, y, bw, h},
            ui::Rect{kPad + (bw + 4.0f) * 2.0f, y, bw, h},
            ui::Rect{kPad + (bw + 4.0f) * 3.0f, y, bw, h},
        };
    }

    void drawHeaderButton(ui::Canvas& c, Btn id, const ui::Rect& r, ui::Icon icon, bool enabled) {
        if (enabled && hover_ == id) c.fill(r, theme::hover, 4.0f);
        c.icon(icon, r, enabled ? (hover_ == id ? theme::text : theme::textDim) : theme::textDisabled, 13.0f);
    }

    void drawActionButton(ui::Canvas& c, Btn id, const ui::Rect& r, std::string_view label, bool enabled) {
        if (r.w <= 4.0f) return;
        const bool hot = enabled && hover_ == id;
        c.fill(r, hot ? theme::hover : theme::inputBg, 4.0f);
        c.frame(r, hot ? theme::accent : theme::border, 4.0f, 1.0f);
        c.text(label, r, enabled ? theme::text : theme::textDisabled, ui::Font::UiSmall, ui::Align::Center);
    }

    Btn hitButton(float x, float y) const {
        const float w = client().w;
        if (newBtnRect(w).contains(x, y)) return Btn::New;
        if (headerFolderBtnRect(w).contains(x, y)) return Btn::OpenPluginsFolder;
        if (reloadBtnRect(w).contains(x, y)) return Btn::Reload;
        const auto bars = actionButtonRects(w);
        if (bars[0].contains(x, y)) return Btn::Run;
        if (bars[1].contains(x, y)) return Btn::Stop;
        if (bars[2].contains(x, y)) return Btn::Output;
        if (bars[3].contains(x, y)) return Btn::Folder;
        return Btn::None;
    }

    void trigger(Btn b) {
        // 呼び先が一覧を作り直す (rows_ が入れ替わる) ので、行への参照ではなく写しを渡す
        const PluginRow* row = selectedRow();
        const std::optional<PluginRow> copy = row ? std::optional<PluginRow>(*row) : std::nullopt;
        const PluginRow* sel = copy ? &*copy : nullptr;
        switch (b) {
            case Btn::New:
                if (onNew) onNew();
                break;
            case Btn::OpenPluginsFolder:
                if (onOpenPluginsFolder) onOpenPluginsFolder();
                break;
            case Btn::Reload:
                if (onReload) onReload();
                break;
            case Btn::Run:
                if (sel && (!sel->commandId.empty() || sel->hasCommands) && onRun) {
                    onRun(sel->pluginName, sel->commandId);
                }
                break;
            case Btn::Stop:
                if (sel && sel->running && onStop) onStop(sel->pluginName);
                break;
            case Btn::Output:
                if (sel && onOutput) onOutput(sel->pluginName);
                break;
            case Btn::Folder:
                if (sel && onFolder) onFolder(sel->pluginName);
                break;
            case Btn::None:
                break;
        }
    }

    std::unique_ptr<ui::ListView> list_;
    size_t pluginCount_ = 0;
    std::vector<PluginRow> all_;   // コマンドの行も含む全部
    std::vector<PluginRow> rows_;  // 画面に出す行 (畳んだプラグインのコマンドを除く)
    std::set<std::string> collapsed_;
    std::string selectedPluginName_;
    std::string selectedCommandId_;
    Btn hover_ = Btn::None;
    Btn pressed_ = Btn::None;
};

json::Value emptyObjectSchema() {
    return json::Value::makeObject().set("type", "object").set("properties", json::Value::makeObject());
}

json::Value propString(const char* desc) {
    return json::Value::makeObject().set("type", "string").set("description", desc);
}

json::Value propNumber(const char* desc) {
    return json::Value::makeObject().set("type", "number").set("description", desc);
}

json::Value makeArray(std::initializer_list<const char*> items) {
    auto arr = json::Value::makeArray();
    for (const char* s : items) arr.push(s);
    return arr;
}

const char* toolchainName(project::Toolchain tc) {
    switch (tc) {
        case project::Toolchain::Msvc: return "msvc";
        case project::Toolchain::ClangCl: return "clang-cl";
        case project::Toolchain::Emscripten: return "emscripten";
    }
    return "msvc";
}

json::Value configToJson(const project::Config& cfg) {
    return json::Value::makeObject()
        .set("id", cfg.id)
        .set("name", cfg.name)
        .set("fromPreset", cfg.fromPreset)
        .set("release", cfg.release)
        .set("toolchain", toolchainName(cfg.toolchain))
        .set("buildDir", core::pathUtf8(cfg.buildDir));
}

std::string loadEmbeddedSdkHeader() {
    HMODULE mod = GetModuleHandleW(nullptr);
    HRSRC res = FindResourceW(mod, MAKEINTRESOURCEW(kSdkHeaderResourceId), RT_RCDATA);
    if (!res) return {};
    HGLOBAL mem = LoadResource(mod, res);
    if (!mem) return {};
    const DWORD size = SizeofResource(mod, res);
    const void* ptr = LockResource(mem);
    if (!ptr || size == 0) return {};
    return std::string(static_cast<const char*>(ptr), size);
}

class PluginFeature final : public Feature, public PluginService {
public:
    explicit PluginFeature(Shell& shell)
        : shell_(shell), panel_(shell.leftParent()), alive_(std::make_shared<bool>(true)) {
        shell_.plugins = this;
        panel_.onNew = [this] { createNewPlugin(); };
        panel_.onOpenPluginsFolder = [this] { openFolderInExplorer(shell_.hwnd(), pluginsDir()); };
        panel_.onReload = [this] { reloadPlugins(); };
        panel_.onRun = [this](const std::string& pluginName, const std::string& cmdId) {
            runPluginOrFirstCommand(pluginName, cmdId);
        };
        panel_.onStop = [this](const std::string& pluginName) { stopPlugin(pluginName, false); };
        panel_.onOutput = [this](const std::string& pluginName) { showPluginOutputFor(pluginName); };
        panel_.onFolder = [this](const std::string& pluginName) { openPluginFolder(pluginName); };
        panel_.onContextMenu = [this](const std::string& pluginName, const std::string& cmdId, POINT screen) {
            showPluginMenu(pluginName, cmdId, screen);
        };

        LeftPanel lp;
        lp.id = "plugins";
        lp.title = core::tr("プラグイン");
        lp.icon = ui::Icon::Plugin;
        lp.hwnd = panel_.hwnd();
        lp.focus = [this] { panel_.focusList(); };
        shell_.addLeft(std::move(lp));

        addFixedCommands();
        reloadPlugins();
        shell_.trustGranted.connect([this] { refreshTargets(); });

        shell_.filesChanged.connect([this](const std::vector<fs::path>& paths) {
            if (shell_.root().empty()) return;
            if (paths.empty()) {
                refreshTargets();
                return;
            }
            for (const auto& [_, m] : manifests_) {
                if (!m.targets) continue;
                for (const auto& w : m.targets->when) {
                    for (const auto& p : paths) {
                        if (whenMatches(shell_.root(), w, p)) {
                            refreshTargets();
                            return;
                        }
                    }
                }
            }
        });

        shell_.buildFinished.connect([this](const project::BuildResult& r) {
            if (r.canceled) return;
            for (const auto& [_, rt] : runtimes_) {
                if (rt && rt->running && rt->server) {
                    rt->server->notifyAll("presto/buildFinished", json::Value::makeObject().set("ok", r.ok));
                }
            }
        });

        shell_.editor().opened.connect([this](editor::Document* d) {
            if (d) applyDecorations(d->path());
        });

        shell_.addTestState("plugin", [this] { return testState(); });
        shell_.addTestOp("plugin", [this](const json::Value& v) { return testOp(v); });
        shell_.addTestOp("plugin.pressTab", [this](const json::Value& v) { return testPressTab(v); });
    }

    ~PluginFeature() override {
        *alive_ = false;
        shell_.plugins = nullptr;
        std::vector<std::string> names;
        for (const auto& [name, _] : runtimes_) names.push_back(name);
        for (const auto& name : names) {
            stopPlugin(name, true, true);
        }
        runtimes_.clear();
    }

private:
    struct PluginRuntime {
        std::string name;
        std::string title;
        uint64_t generation = 0;
        std::shared_ptr<core::Process> proc;
        std::shared_ptr<mcp::Server> server;
        mcp::ConnectionId connId = 0;
        DWORD pid = 0;
        bool running = false;
        std::string lastCommandId;
        std::string tabId;
        std::unique_ptr<PluginTab> tab;
        std::deque<std::string> stderrLines;
    };

    void addFixedCommands() {
        auto& cmds = shell_.commands();

        cmds.add({
            "plugin.panel",
            core::tr("プラグインを表示"),
            {},
            [this] { togglePanel(); },
            {},
            false,
            Focus::Other,
            Group::Plugin,
        });

        cmds.add({
            "plugin.new",
            core::tr("新しいプラグイン…"),
            {},
            [this] { createNewPlugin(); },
            {},
            false,
            Focus::Other,
            Group::Plugin,
        });

        cmds.add({
            "plugin.openFolder",
            core::tr("プラグインのフォルダーを開く"),
            {},
            [this] { openFolderInExplorer(shell_.hwnd(), pluginsDir()); },
            {},
            false,
            Focus::Other,
            Group::Plugin,
        });

        cmds.add({
            "plugin.reload",
            core::tr("プラグインを再読み込み"),
            {},
            [this] { reloadPlugins(); },
            {},
            false,
            Focus::Other,
            Group::Plugin,
        });

        cmds.add({
            "plugin.stop",
            core::tr("実行中のプラグインを止める…"),
            {},
            [this] { pickAndStopPlugin(); },
            [this] { return hasRunningPlugin(); },
            false,
            Focus::Other,
            Group::Plugin,
        });

        cmds.add({
            "plugin.output",
            core::tr("プラグインの出力を表示"),
            {},
            [this] { showPluginOutput(); },
            {},
            false,
            Focus::Other,
            Group::Plugin,
        });
    }

    bool hasRunningPlugin() const {
        for (const auto& [_, rt] : runtimes_) {
            if (rt && rt->running) return true;
        }
        return false;
    }

    void reloadPlugins() {
        auto& cmds = shell_.commands();
        cmds.removeIf([this](const Command& c) { return registeredDynamicIds_.contains(c.id); });
        registeredDynamicIds_.clear();

        PluginLoadResult loaded = loadPlugins(pluginsDir(), bundledPluginsDir());
        manifests_.clear();
        std::vector<editor::LanguageSpec> pluginLangs;
        for (auto& m : loaded.plugins) {
            const std::string name = m.name;
            for (const auto& lang : m.languages) pluginLangs.push_back(lang);
            for (const auto& cmd : m.commands) {
                const std::string fullId = pluginCommandId(m.name, cmd.id);
                const std::string fullTitle = pluginCommandTitle(m.title, cmd.title);
                registeredDynamicIds_.insert(fullId);
                cmds.add({
                    fullId,
                    fullTitle,
                    {},
                    [this, pluginName = m.name, cmdId = cmd.id] { runPluginCommand(pluginName, cmdId); },
                    {},
                    false,
                    Focus::Other,
                    Group::Plugin,
                });
            }
            manifests_[name] = std::move(m);
        }

        if (editor::setPluginLanguages(std::move(pluginLangs))) shell_.editor().refreshLanguages();
        shell_.setProblems("plugins", std::move(loaded.problems));
        syncPanel();
        shell_.refreshCommands();
        refreshTargets();
        manifestsChanged();
    }

    const std::vector<PluginTarget>& targets() const override { return targets_; }

    std::string pluginTitle(const std::string& pluginName) const override {
        const auto it = manifests_.find(pluginName);
        return it == manifests_.end() ? pluginName : it->second.title;
    }

    std::vector<PluginLanguageServer> languageServers() const override {
        std::vector<PluginLanguageServer> out;
        for (const auto& [_, m] : manifests_) {
            for (const auto& lsp : m.languageServers) {
                if (lsp.languages.empty()) continue;
                out.push_back({m.name, m.title, m.dir, lsp.languages, lsp.command, lsp.initializationOptions});
            }
        }
        return out;
    }

    std::vector<PluginDebugger> debuggers() const override {
        std::vector<PluginDebugger> out;
        for (const auto& [_, m] : manifests_) {
            for (const auto& dbg : m.debuggers) {
                out.push_back({m.name, m.title, m.dir, dbg});
            }
        }
        return out;
    }

    std::vector<PluginPreview> previews() const override {
        std::vector<PluginPreview> out;
        for (const bool bundled : {false, true}) {
            for (const auto& [_, m] : manifests_) {
                if (isBundledPluginDir(m.dir) != bundled) continue;
                for (const auto& p : m.previews) out.push_back({m.name, p});
            }
        }
        return out;
    }

    void refreshTargets() override {
        const uint64_t gen = ++targetsGen_;
        const fs::path root = shell_.root();
        if (root.empty() || !shell_.trusted()) {
            targets_.clear();
            shell_.setProblems("plugin-targets", {});
            targetsChanged();
            return;
        }

        struct Job {
            std::string pluginName;
            std::string pluginTitle;
            fs::path exe;
            std::vector<std::wstring> args;
            Expand expand;
        };

        const core::Environment env = core::currentEnvironment();

        std::vector<Job> jobs;
        std::vector<project::Problem> immediateProblems;
        std::error_code ec;

        for (const auto& [_, m] : manifests_) {
            if (!m.targets) continue;
            const bool matched = std::ranges::any_of(m.targets->when, [&](const std::string& w) { return whenExists(root, w); });
            if (!matched) continue;

            Expand e;
            e.plugin = m.dir;
            e.folder = root;

            std::vector<std::wstring> expanded;
            expanded.reserve(m.targets->command.size());
            for (const auto& arg : m.targets->command) expanded.push_back(expandArg(arg, e));

            const fs::path exe = resolveProgram(expanded.front(), env);
            if (exe.empty()) {
                immediateProblems.push_back({core::trf("ターゲット取得プログラムが見つかりません: {}", core::toUtf8(expanded.front())),
                                             core::trf("プラグイン '{}' のコマンドを実行できません", m.title),
                                             core::tr("必要なツールをインストールするか、PATH と plugin.json を確認してください")});
                continue;
            }
            expanded.erase(expanded.begin());
            jobs.push_back({m.name, m.title, exe, std::move(expanded), std::move(e)});
        }

        if (jobs.empty()) {
            targets_.clear();
            shell_.setProblems("plugin-targets", std::move(immediateProblems));
            targetsChanged();
            return;
        }

        std::thread([this, post = shell_.post(), alive = std::weak_ptr<bool>(alive_), gen, jobs = std::move(jobs),
                     problems = std::move(immediateProblems), root, env]() mutable {
            std::vector<PluginTarget> allTargets;
            for (const auto& job : jobs) {
                const ListResult lr = listTargets(job.exe, job.args, root, env);
                if (!lr.ok) {
                    problems.push_back({core::trf("プラグイン '{}' のターゲット取得に失敗しました", job.pluginTitle),
                                        lr.error,
                                        core::tr("プラグインの設定と出力を確認してください")});
                    continue;
                }
                std::vector<std::string> parseErrors;
                auto parsed = parseTargets(lr.result, job.pluginName, job.expand, &parseErrors);
                for (const auto& err : parseErrors) {
                    problems.push_back({core::trf("プラグイン '{}' のターゲット定義に不正な項目があります", job.pluginTitle),
                                        err,
                                        core::tr("プラグインの presto/listTargets の応答を確認してください")});
                }
                for (auto& t : parsed) allTargets.push_back(std::move(t));
            }
            post([this, alive, gen, allTargets = std::move(allTargets), problems = std::move(problems)]() mutable {
                if (alive.expired() || gen != targetsGen_) return;
                targets_ = std::move(allTargets);
                shell_.setProblems("plugin-targets", std::move(problems));
                targetsChanged();
            });
        }).detach();
    }

    void togglePanel() {
        if (shell_.activeLeft() == "plugins") shell_.hideLeft();
        else shell_.showLeft("plugins", true);
    }

    bool isPluginRunning(const std::string& pluginName) const {
        const auto it = runtimes_.find(pluginName);
        return it != runtimes_.end() && it->second && it->second->running;
    }

    void syncPanel() {
        std::vector<PluginRow> rows;
        for (const auto& [_, m] : manifests_) {
            const bool running = isPluginRunning(m.name);
            const bool bundled = isBundledPluginDir(m.dir);
            PluginRow parent;
            parent.pluginName = m.name;
            parent.depth = 0;
            parent.running = running;
            parent.hasCommands = !m.commands.empty();
            parent.icon = running ? ui::Icon::Play : ui::Icon::Stop;
            parent.iconColor = running ? theme::ok : theme::textDim;
            parent.text = m.title;
            parent.detail = std::string(bundled ? core::tr("同梱") : core::tr("利用者")) + " · " +
                            std::string(running ? core::tr("実行中") : core::tr("停止中"));
            rows.push_back(std::move(parent));

            for (const auto& cmd : m.commands) {
                PluginRow child;
                child.pluginName = m.name;
                child.commandId = cmd.id;
                child.depth = 1;
                child.running = running;
                child.hasCommands = true;
                child.icon = ui::Icon::Code;
                child.iconColor = theme::textDim;
                child.text = cmd.title;
                child.detail = pluginCommandId(m.name, cmd.id);
                rows.push_back(std::move(child));
            }
        }
        panel_.setRows(manifests_.size(), std::move(rows));
    }

    void runPluginOrFirstCommand(const std::string& pluginName, const std::string& cmdId) {
        if (!cmdId.empty()) {
            runPluginCommand(pluginName, cmdId);
            return;
        }
        const auto it = manifests_.find(pluginName);
        if (it == manifests_.end() || it->second.commands.empty()) return;
        runPluginCommand(pluginName, it->second.commands.front().id);
    }

    void openPluginFolder(const std::string& pluginName) {
        const auto it = manifests_.find(pluginName);
        if (it == manifests_.end()) return;
        openFolderInExplorer(shell_.hwnd(), it->second.dir);
    }

    void showPluginMenu(const std::string& pluginName, const std::string& cmdId, POINT screen) {
        (void)cmdId;
        const auto it = manifests_.find(pluginName);
        if (it == manifests_.end()) return;
        const PluginManifest& m = it->second;
        const bool running = isPluginRunning(pluginName);

        std::vector<ui::MenuItem> items;
        if (m.commands.size() == 1) {
            const auto& cmd = m.commands.front();
            items.push_back({core::trf("実行: {}", cmd.title),
                             [this, pluginName, id = cmd.id] { runPluginCommand(pluginName, id); }, true});
        } else if (!m.commands.empty()) {
            std::vector<ui::MenuItem> runChildren;
            runChildren.reserve(m.commands.size());
            for (const auto& cmd : m.commands) {
                runChildren.push_back(
                    {cmd.title, [this, pluginName, id = cmd.id] { runPluginCommand(pluginName, id); }, true});
            }
            items.push_back({core::tr("実行"), {}, true, false, std::move(runChildren)});
        }
        items.push_back({core::tr("停止"), [this, pluginName] { stopPlugin(pluginName, false); }, running});
        items.push_back({core::tr("出力を表示"), [this, pluginName] { showPluginOutputFor(pluginName); }, true});
        items.push_back({core::tr("フォルダーを開く"), [this, pluginName] { openPluginFolder(pluginName); }, true});
        ui::popupMenu(shell_.hwnd(), screen, items);
    }

    PluginRuntime& ensureRuntime(const PluginManifest& m) {
        auto& slot = runtimes_[m.name];
        if (!slot) {
            slot = std::make_unique<PluginRuntime>();
            slot->name = m.name;
            slot->tabId = "plugin:" + m.name;
        }
        slot->title = m.title;
        return *slot;
    }

    void runPluginCommand(const std::string& pluginName, const std::string& cmdId) {
        const auto it = manifests_.find(pluginName);
        if (it == manifests_.end()) return;
        const PluginManifest& manifest = it->second;
        PluginRuntime& rt = ensureRuntime(manifest);
        rt.lastCommandId = cmdId;

        if (!rt.running) {
            if (!startPlugin(manifest, rt)) return;
        }
        if (rt.server) {
            rt.server->notifyAll("presto/command", json::Value::makeObject().set("id", cmdId));
        }
    }

    bool startPlugin(const PluginManifest& manifest, PluginRuntime& rt) {
        if (!shell_.root().empty() && !shell_.trusted()) {
            shell_.editor().showNotice({"plugin", core::tr("制限モードでは使えません"), theme::warning, {}, nullptr});
            return false;
        }
        const uint64_t gen = ++rt.generation;
        rt.stderrLines.clear();
        if (rt.tab) rt.tab->setStarting();

        auto server = std::make_shared<mcp::Server>(shell_.post());
        if (shell_.ai) {
            shell_.ai->registerIdeTools(*server);
        }
        registerPluginTools(*server, manifest.name, gen);

        core::Environment env = core::currentEnvironment();
        env[L"PRESTOIDE_PLUGIN_DIR"] = manifest.dir.wstring();
        env[L"PRESTOIDE_PROJECT_ROOT"] = shell_.root().wstring();

        core::ProcessOptions opts;
        opts.exe = manifest.exe;
        opts.args = manifest.args;
        opts.cwd = manifest.dir;
        opts.env = &env;

        // send コールバックは Process 起動後に process を差し込む
        struct SendState {
            std::mutex mu;
            std::weak_ptr<core::Process> proc;
        };
        auto sendState = std::make_shared<SendState>();
        const mcp::ConnectionId connId = server->attach(mcp::TransportKind::Other, [sendState](std::string_view msg) {
            std::shared_ptr<core::Process> p;
            {
                std::lock_guard lk(sendState->mu);
                p = sendState->proc.lock();
            }
            if (!p) return false;
            std::string line;
            line.reserve(msg.size() + 1);
            line.append(msg);
            line.push_back('\n');
            return p->write(line);
        });

        auto stdoutSplitter = std::make_shared<LineSplitter>();
        auto stderrSplitter = std::make_shared<LineSplitter>();
        stderrSplitter->maxLine = kMaxPluginLogLine;
        stderrSplitter->splitLong = true;
        auto alive = alive_;
        auto post = shell_.post();
        const std::string pluginName = manifest.name;

        std::string startErr;
        std::unique_ptr<core::Process> started = core::Process::start(
            opts,
            [this, alive, post, pluginName, gen, server, connId, stdoutSplitter](std::string_view chunk) {
                if (stdoutSplitter->overflowed) return;
                stdoutSplitter->feed(chunk, [&](std::string_view line) {
                    if (!line.empty()) server->receive(connId, line);
                });
                if (!stdoutSplitter->overflowed) return;
                post([this, alive, pluginName, gen] {
                    if (*alive) stopOversized(pluginName, gen);
                });
            },
            [this, alive, post, pluginName, gen, stderrSplitter](std::string_view chunk) {
                std::vector<std::string> lines;
                stderrSplitter->feed(chunk, [&](std::string_view line) { lines.emplace_back(line); });
                if (lines.empty()) return;
                post([this, alive, pluginName, gen, lines = std::move(lines)]() mutable {
                    if (!*alive) return;
                    appendStderr(pluginName, gen, lines);
                });
            },
            [this, alive, post, pluginName, gen, stderrSplitter](int exitCode) {
                std::vector<std::string> tail;
                stderrSplitter->flush([&](std::string_view line) { tail.emplace_back(line); });
                post([this, alive, pluginName, gen, exitCode, tail = std::move(tail)]() mutable {
                    if (!*alive) return;
                    if (!tail.empty()) appendStderr(pluginName, gen, tail);
                    onPluginExited(pluginName, gen, exitCode);
                });
            },
            &startErr);

        if (!started) {
            server->detach(connId);
            shell_.editor().showNotice(
                {"plugin.start",
                 core::trf("プラグイン '{}' を起動できませんでした: {}", manifest.title, startErr),
                 theme::error,
                 {},
                 nullptr});
            return false;
        }

        std::shared_ptr<core::Process> sharedProc(std::move(started));
        {
            std::lock_guard lk(sendState->mu);
            sendState->proc = sharedProc;
        }

        rt.proc = std::move(sharedProc);
        rt.server = std::move(server);
        rt.connId = connId;
        rt.pid = rt.proc->pid();
        rt.running = true;
        syncPanel();
        shell_.refreshCommands();
        return true;
    }

    // 1 行 (1 つのメッセージ) が上限を超えた。メモリーを使い切る前に止める
    void stopOversized(const std::string& pluginName, uint64_t gen) {
        const auto it = runtimes_.find(pluginName);
        if (it == runtimes_.end() || !it->second || it->second->generation != gen) return;
        const std::string title = it->second->title.empty() ? pluginName : it->second->title;
        stopPlugin(pluginName, false);
        shell_.editor().showNotice({"plugin.output",
                                    core::trf("プラグイン '{}' の出力が大きすぎるので止めました (1 行の上限 {} MB)", title, kMaxPluginMessage >> 20),
                                    theme::error,
                                    {},
                                    nullptr});
    }

    void appendStderr(const std::string& pluginName, uint64_t gen, const std::vector<std::string>& lines) {
        const auto it = runtimes_.find(pluginName);
        if (it == runtimes_.end() || !it->second || it->second->generation != gen) return;
        auto& q = it->second->stderrLines;
        for (const auto& line : lines) {
            q.push_back(line);
            while (q.size() > kMaxStderrLines) q.pop_front();
        }
    }

    void onPluginExited(const std::string& pluginName, uint64_t gen, int exitCode) {
        const auto it = runtimes_.find(pluginName);
        if (it == runtimes_.end() || !it->second || it->second->generation != gen) return;
        PluginRuntime& rt = *it->second;
        rt.running = false;
        dropDecorations(pluginName, true);
        if (rt.server) {
            rt.server->detach(rt.connId);
            rt.server.reset();
        }
        rt.connId = 0;
        if (rt.proc) {
            // 読み取りスレッドの合流は終了後だが念のため裏で解放する
            auto procToDrop = std::move(rt.proc);
            std::thread([procToDrop = std::move(procToDrop)]() mutable { procToDrop.reset(); }).detach();
        }
        rt.pid = 0;
        if (rt.tab) {
            rt.tab->setExited(exitCode);
        }
        syncPanel();
        shell_.refreshCommands();
    }

    void stopPlugin(const std::string& pluginName, bool closeTab, bool immediate = false) {
        const auto it = runtimes_.find(pluginName);
        if (it == runtimes_.end() || !it->second) return;
        PluginRuntime& rt = *it->second;

        ++rt.generation;
        rt.running = false;
        rt.pid = 0;
        dropDecorations(pluginName, !immediate);

        std::shared_ptr<mcp::Server> server = std::move(rt.server);
        const mcp::ConnectionId connId = std::exchange(rt.connId, 0);
        std::shared_ptr<core::Process> proc = std::move(rt.proc);

        if (server) {
            server->notifyAll("presto/shutdown", json::Value::makeObject());
            server->detach(connId);
        }
        if (proc) {
            proc->closeStdin();
            if (immediate) {
                proc->kill();
                proc.reset();
            } else {
                std::thread([proc = std::move(proc)]() mutable {
                    for (int i = 0; i < 40 && proc->running(); ++i) Sleep(50);
                    if (proc->running()) proc->kill();
                    proc.reset();
                }).detach();
            }
        }

        if (closeTab && rt.tab) {
            closePluginTab(rt);
        } else if (rt.tab) {
            rt.tab->setExited(0);
        }
        syncPanel();
        shell_.refreshCommands();
    }

    void closePluginTab(PluginRuntime& rt) {
        if (!rt.tab) return;
        rt.tab->detach();
        shell_.removeTab(rt.tabId);
        // クリックや onClose コールバック内から安全に解放するため次フレームで破棄する
        auto tabToDrop = std::shared_ptr<PluginTab>(std::move(rt.tab));
        shell_.post()([tabToDrop = std::move(tabToDrop)]() mutable { tabToDrop.reset(); });
    }

    void registerPluginTools(mcp::Server& server, const std::string& pluginName, uint64_t gen) {
        // 1. presto_attachWindow
        server.registerTool({
            .name = "presto_attachWindow",
            .description = "Embed the plugin's top-level window into a PrestoIDE editor tab.",
            .inputSchema = json::Value::makeObject()
                               .set("type", "object")
                               .set("properties",
                                    json::Value::makeObject()
                                        .set("hwnd", propNumber("Decimal HWND of the plugin's top-level window"))
                                        .set("title", propString("Optional tab title")))
                               .set("required", makeArray({"hwnd"})),
            .call = [this, pluginName, gen](const json::Value& args, mcp::Respond respond) {
                handleAttachWindow(pluginName, gen, args, std::move(respond));
            },
        });

        // 2. presto_detachWindow
        server.registerTool({
            .name = "presto_detachWindow",
            .description = "Detach the embedded window and close the plugin tab.",
            .inputSchema = emptyObjectSchema(),
            .call = [this, pluginName, gen](const json::Value&, mcp::Respond respond) {
                handleDetachWindow(pluginName, gen, std::move(respond));
            },
        });

        // 3. presto_notify
        server.registerTool({
            .name = "presto_notify",
            .description = "Show a notification banner in PrestoIDE.",
            .inputSchema = json::Value::makeObject()
                               .set("type", "object")
                               .set("properties",
                                    json::Value::makeObject()
                                        .set("text", propString("Notification message text"))
                                        .set("level", propString("info, warning, or error")))
                               .set("required", makeArray({"text"})),
            .call = [this](const json::Value& args, mcp::Respond respond) {
                handleNotify(args, std::move(respond));
            },
        });

        // 4. presto_buildTargets
        server.registerTool({
            .name = "presto_buildTargets",
            .description = "Get build configurations, targets, and artifact paths for the current project.",
            .inputSchema = emptyObjectSchema(),
            .call = [this](const json::Value&, mcp::Respond respond) { handleBuildTargets(std::move(respond)); },
        });

        // 5. presto_setDecorations
        server.registerTool({
            .name = "presto_setDecorations",
            .description =
                "Color the background of lines in a file (for example a profiler's hot lines). Replaces what this plugin set "
                "on that file before; an empty lines array removes it. At most 10 distinct colors show at once per file "
                "(close colors are merged). Lines follow the text when the user edits.",
            .inputSchema = json::Value::makeObject()
                               .set("type", "object")
                               .set("properties",
                                    json::Value::makeObject()
                                        .set("file", propString("Absolute or workspace-relative path"))
                                        .set("lines", json::Value::makeObject()
                                                          .set("type", "array")
                                                          .set("description", "[{ \"line\": 1-based line number, \"color\": \"#RRGGBB\" }, ...]")))
                               .set("required", makeArray({"file", "lines"})),
            .call = [this, pluginName, gen](const json::Value& args, mcp::Respond respond) {
                handleSetDecorations(pluginName, gen, args, std::move(respond));
            },
        });

        // 6. presto_clearDecorations
        server.registerTool({
            .name = "presto_clearDecorations",
            .description = "Remove the line colors this plugin set: on one file, or on all files when file is omitted.",
            .inputSchema = json::Value::makeObject()
                               .set("type", "object")
                               .set("properties", json::Value::makeObject().set("file", propString("Optional path; omit to clear everything")))
                               .set("required", json::Value::makeArray()),
            .call = [this, pluginName, gen](const json::Value& args, mcp::Respond respond) {
                handleClearDecorations(pluginName, gen, args, std::move(respond));
            },
        });
    }

    // ---- 行の背景色 (presto_setDecorations) ----

    fs::path resolveDecorationFile(const std::string& raw) const {
        if (raw.empty()) return {};
        fs::path p = core::pathFromUtf8(raw);
        if (p.is_relative() && !shell_.root().empty()) p = shell_.root() / p;
        return p.lexically_normal();
    }

    bool decorationCallerAlive(const std::string& pluginName, uint64_t gen) const {
        const auto it = runtimes_.find(pluginName);
        return it != runtimes_.end() && it->second && it->second->generation == gen && it->second->running;
    }

    // 開いている文書に、いま付いている装飾を反映する
    void applyDecorations(const fs::path& file) {
        editor::Document* d = shell_.editor().find(file);
        if (!d) return;
        std::vector<editor::LineTint> tints;
        for (const auto& l : decorations_.merged(file)) tints.push_back({l.line, ui::Color{l.rgb}});
        d->setBackgrounds(std::move(tints));
    }

    void dropDecorations(const std::string& pluginName, bool refresh) {
        const auto files = decorations_.clearOwner(pluginName);
        if (!refresh) return;
        for (const auto& f : files) applyDecorations(f);
    }

    void handleSetDecorations(const std::string& pluginName, uint64_t gen, const json::Value& args, mcp::Respond respond) {
        if (!decorationCallerAlive(pluginName, gen)) {
            respond(mcp::ToolResult::errorText("Plugin is not running"));
            return;
        }
        std::string error;
        int count = 0;
        if (!setDecorations(pluginName, args["file"].str(), args["lines"], &error, &count)) {
            respond(mcp::ToolResult::errorText(error));
            return;
        }
        respond(mcp::ToolResult::okText(json::dump(json::Value::makeObject().set("ok", true).set("lines", count))));
    }

    // presto_setDecorations の本体 (テスト用の操作からも使う)。失敗は理由を error に入れて false
    bool setDecorations(const std::string& owner, const std::string& rawFile, const json::Value& linesJson, std::string* error, int* count) {
        const fs::path file = resolveDecorationFile(rawFile);
        if (file.empty()) {
            *error = "file is required";
            return false;
        }
        auto lines = parseDecorationLines(linesJson, error);
        if (!lines) return false;
        *count = static_cast<int>(lines->size());
        decorations_.set(owner, file, std::move(*lines));
        applyDecorations(file);
        return true;
    }

    void handleClearDecorations(const std::string& pluginName, uint64_t gen, const json::Value& args, mcp::Respond respond) {
        if (!decorationCallerAlive(pluginName, gen)) {
            respond(mcp::ToolResult::errorText("Plugin is not running"));
            return;
        }
        if (const fs::path file = resolveDecorationFile(args["file"].str()); !file.empty()) {
            decorations_.set(pluginName, file, {});
            applyDecorations(file);
        } else {
            dropDecorations(pluginName, true);
        }
        respond(mcp::ToolResult::okText(json::dump(json::Value::makeObject().set("ok", true))));
    }

    void handleAttachWindow(const std::string& pluginName, uint64_t gen, const json::Value& args, mcp::Respond respond) {
        const auto it = runtimes_.find(pluginName);
        if (it == runtimes_.end() || !it->second || it->second->generation != gen || !it->second->running) {
            respond(mcp::ToolResult::errorText("Plugin is not running"));
            return;
        }
        PluginRuntime& rt = *it->second;

        const json::Value* hwndVal = args.find("hwnd");
        if (!hwndVal || !hwndVal->isNumber()) {
            respond(mcp::ToolResult::errorText("hwnd (number) is required"));
            return;
        }
        const auto rawHwnd = static_cast<uintptr_t>(hwndVal->integer());
        HWND child = reinterpret_cast<HWND>(rawHwnd);
        const std::string title = args["title"].str().empty() ? rt.title : args["title"].str();

        if (!rt.tab) {
            auto tab = std::make_unique<PluginTab>(shell_.sideParent(), shell_.post(), title);
            tab->onStop = [this, pluginName] { stopPlugin(pluginName, false); };
            tab->onRestart = [this, pluginName] {
                const auto rit = runtimes_.find(pluginName);
                if (rit == runtimes_.end() || !rit->second) return;
                const std::string cmd = rit->second->lastCommandId;
                if (!cmd.empty()) runPluginCommand(pluginName, cmd);
            };
            PluginTab* rawTab = tab.get();
            rt.tab = std::move(tab);
            shell_.addTab(rt.tabId, title, ui::Icon::Plugin, rawTab, [this, pluginName] {
                stopPlugin(pluginName, true);
            });
        } else {
            shell_.setTabTitle(rt.tabId, title);
        }

        std::string attachErr;
        if (!rt.tab->attach(child, rt.pid, &attachErr)) {
            respond(mcp::ToolResult::errorText(attachErr));
            return;
        }

        shell_.showTab(rt.tabId, true);
        respond(mcp::ToolResult::okText(json::dump(json::Value::makeObject().set("ok", true))));
    }

    void handleDetachWindow(const std::string& pluginName, uint64_t gen, mcp::Respond respond) {
        const auto it = runtimes_.find(pluginName);
        if (it == runtimes_.end() || !it->second || it->second->generation != gen) {
            respond(mcp::ToolResult::okText(json::dump(json::Value::makeObject().set("ok", true))));
            return;
        }
        closePluginTab(*it->second);
        respond(mcp::ToolResult::okText(json::dump(json::Value::makeObject().set("ok", true))));
    }

    void handleNotify(const json::Value& args, mcp::Respond respond) {
        const std::string text = args["text"].str();
        if (text.empty()) {
            respond(mcp::ToolResult::errorText("text is required"));
            return;
        }
        const std::string level = args["level"].str("info");
        ui::Color accent = theme::info;
        if (level == "warning") accent = theme::warning;
        else if (level == "error") accent = theme::error;

        lastNoticeText_ = text;
        lastNoticeLevel_ = level;
        shell_.editor().showNotice({"plugin.notify", text, accent, {}, nullptr});
        respond(mcp::ToolResult::okText(json::dump(json::Value::makeObject().set("ok", true))));
    }

    void handleBuildTargets(mcp::Respond respond) {
        auto out = json::Value::makeObject();
        project::Project* proj = shell_.project();
        out.set("hasProject", proj != nullptr).set("root", core::pathUtf8(shell_.root()));
        out.set("selectedTarget", shell_.build ? shell_.build->target() : std::string());

        auto configsArr = json::Value::makeArray();
        auto targetsArr = json::Value::makeArray();
        if (proj) {
            if (const project::Config* active = proj->activeConfig()) {
                out.set("activeConfig", configToJson(*active));
            }
            for (const auto& cfg : proj->configs()) {
                configsArr.push(configToJson(cfg));
            }
            for (const auto& t : proj->targets()) {
                targetsArr.push(json::Value::makeObject()
                                    .set("name", t.name)
                                    .set("type", t.type)
                                    .set("artifact", core::pathUtf8(t.artifact))
                                    .set("runnable", t.runnable));
            }
        }
        out.set("configs", std::move(configsArr)).set("targets", std::move(targetsArr));
        respond(mcp::ToolResult::okText(json::dump(out)));
    }

    void pickAndStopPlugin() {
        std::vector<std::string> names;
        std::vector<ui::PickItem> items;
        for (const auto& [name, rt] : runtimes_) {
            if (!rt || !rt->running) continue;
            names.push_back(name);
            items.push_back({rt->title, "PID " + std::to_string(rt->pid), name, ui::Icon::Stop});
        }
        if (items.empty()) {
            shell_.editor().showNotice(
                {"plugin.stop", core::tr("実行中のプラグインはありません"), theme::info, {}, nullptr});
            return;
        }
        ui::pick(shell_.hwnd(), std::move(items), {.placeholder = core::tr("停止するプラグインを選択")},
                 [this, names = std::move(names)](int idx) {
                     if (idx < 0 || static_cast<size_t>(idx) >= names.size()) return;
                     stopPlugin(names[static_cast<size_t>(idx)], false);
                 });
    }

    void showPluginOutputFor(const std::string& name) {
        std::string title = name;
        if (const auto mit = manifests_.find(name); mit != manifests_.end()) {
            title = mit->second.title;
        }
        const auto it = runtimes_.find(name);
        std::vector<ui::PickItem> lineItems;
        if (it == runtimes_.end() || !it->second || it->second->stderrLines.empty()) {
            lineItems.push_back({core::tr("出力はまだありません"), "", "", ui::Icon::Info});
        } else {
            title = it->second->title;
            for (const auto& ln : it->second->stderrLines) {
                lineItems.push_back({ln, "", "", ui::Icon::None});
            }
        }
        ui::pick(shell_.hwnd(), std::move(lineItems),
                 {.placeholder = core::trf("プラグインの出力: {}", title)}, [](int) {});
    }

    void showPluginOutput() {
        std::vector<std::string> names;
        std::vector<ui::PickItem> items;
        for (const auto& [name, rt] : runtimes_) {
            if (!rt) continue;
            names.push_back(name);
            const std::string detail = core::trf("{} 行{}", rt->stderrLines.size(),
                                                 rt->running ? core::tr(" (実行中)") : "");
            items.push_back({rt->title, detail, name, ui::Icon::Terminal});
        }
        if (items.empty()) {
            ui::pick(shell_.hwnd(),
                     {{core::tr("プラグインの出力はありません"), core::tr("プラグインを起動すると標準エラーの出力がここに残ります"), "",
                       ui::Icon::Info}},
                     {.placeholder = core::tr("プラグインの出力")}, [](int) {});
            return;
        }
        if (names.size() == 1) {
            showPluginOutputFor(names.front());
            return;
        }
        ui::pick(shell_.hwnd(), std::move(items), {.placeholder = core::tr("出力を表示するプラグインを選択")},
                 [this, post = shell_.post(), names = std::move(names)](int idx) {
                     if (idx < 0 || static_cast<size_t>(idx) >= names.size()) return;
                     const std::string chosen = names[static_cast<size_t>(idx)];
                     post([this, chosen] { showPluginOutputFor(chosen); });
                 });
    }

    void createNewPlugin() {
        std::string name;
        std::string title = core::tr("プラグイン名 (先頭は英字、英数字と _ -)");
        fs::path dest;
        for (;;) {
            const auto answer = ui::prompt(shell_.hwnd(), title, name);
            if (!answer) return;
            name = *answer;
            if (const auto err = validateProjectName(name)) {
                title = core::trf("プラグイン名 — {}", *err);
                continue;
            }
            dest = (pluginsDir() / core::pathFromUtf8(name)).lexically_normal();
            std::error_code ec;
            if (fs::exists(dest, ec)) {
                title = core::tr("プラグイン名 — 同じ名前のフォルダーが既にあります");
                continue;
            }
            break;
        }

        const std::string sdkHeader = loadEmbeddedSdkHeader();
        if (sdkHeader.empty()) {
            shell_.editor().showNotice(
                {"plugin.new", core::tr("プラグイン SDK のリソースを読み込めませんでした"), theme::error, {}, nullptr});
            return;
        }

        std::string err;
        if (!createPluginScaffold(dest, name, sdkHeader, &err)) {
            shell_.editor().showNotice(
                {"plugin.new", core::trf("プラグインを作成できませんでした: {}", err), theme::error, {}, nullptr});
            return;
        }

        reloadPlugins();
        shell_.openInNewWindow(dest);
    }

    json::Value testState() const {
        auto out = json::Value::makeObject();
        auto loaded = json::Value::makeArray();
        for (const auto& [_, m] : manifests_) {
            auto cmds = json::Value::makeArray();
            for (const auto& c : m.commands) {
                cmds.push(json::Value::makeObject()
                              .set("id", c.id)
                              .set("fullId", pluginCommandId(m.name, c.id))
                              .set("title", c.title));
            }
            loaded.push(json::Value::makeObject()
                            .set("name", m.name)
                            .set("title", m.title)
                            .set("exe", core::pathUtf8(m.exe))
                            .set("commands", std::move(cmds)));
        }
        out.set("loaded", std::move(loaded));

        auto runningArr = json::Value::makeArray();
        for (const auto& [_, rt] : runtimes_) {
            if (!rt) continue;
            auto item = json::Value::makeObject()
                            .set("name", rt->name)
                            .set("title", rt->title)
                            .set("running", rt->running)
                            .set("pid", static_cast<int>(rt->pid))
                            .set("generation", static_cast<long long>(rt->generation));
            auto errArr = json::Value::makeArray();
            for (const auto& ln : rt->stderrLines) errArr.push(ln);
            item.set("stderr", std::move(errArr));
            if (rt->tab) item.set("tab", rt->tab->testState());
            runningArr.push(std::move(item));
        }
        out.set("runtimes", std::move(runningArr));

        auto rows = json::Value::makeArray();
        for (const auto& r : panel_.rows()) {
            rows.push(json::Value::makeObject()
                          .set("name", r.pluginName)
                          .set("commandId", r.commandId)
                          .set("depth", r.depth)
                          .set("text", r.text)
                          .set("detail", r.detail));
        }
        out.set("rows", std::move(rows));
        out.set("selected", json::Value::makeObject()
                                .set("name", panel_.selectedPluginName())
                                .set("commandId", panel_.selectedCommandId()));

        auto targetsArr = json::Value::makeArray();
        for (const auto& t : targets_) targetsArr.push(t.id());
        out.set("targets", std::move(targetsArr));

        out.set("lastNotice", json::Value::makeObject().set("text", lastNoticeText_).set("level", lastNoticeLevel_));
        return out;
    }

    json::Value testOp(const json::Value& v) {
        const std::string action = v["action"].str();
        if (action == "select") {
            const std::string name = v["name"].str();
            const std::string cmdId = v["commandId"].str();
            if (!panel_.selectByKey(name, cmdId)) {
                return json::Value::makeObject().set("error", "plugin row not found");
            }
            return json::Value::makeObject().set("ok", true);
        }
        if (action == "press") {
            const std::string id = v["id"].str();
            const bool pressed = panel_.pressButton(id);
            return json::Value::makeObject().set("ok", pressed);
        }
        if (action == "decorate") {  // presto_setDecorations と同じ道を通す。プラグインの代わりに所有者を名乗る
            std::string error;
            int count = 0;
            if (!setDecorations(v["owner"].str("test"), v["file"].str(), v["lines"], &error, &count))
                return json::Value::makeObject().set("error", error);
            return json::Value::makeObject().set("ok", true).set("lines", count);
        }
        if (action == "undecorate") {
            dropDecorations(v["owner"].str("test"), true);
            return json::Value::makeObject().set("ok", true);
        }
        return json::Value::makeObject().set("error", "unknown action: " + action);
    }

    json::Value testPressTab(const json::Value& v) {
        const std::string name = v["name"].str();
        const std::string id = v["id"].str();
        const auto it = runtimes_.find(name);
        if (it == runtimes_.end() || !it->second || !it->second->tab) {
            return json::Value::makeObject().set("error", "plugin tab not found: " + name);
        }
        const bool pressed = it->second->tab->press(id);
        return json::Value::makeObject().set("ok", pressed);
    }

    Shell& shell_;
    PluginsPanel panel_;
    std::shared_ptr<bool> alive_;
    std::map<std::string, PluginManifest> manifests_;
    PluginDecorations decorations_;  // プラグインがつけた行の背景色
    std::set<std::string> registeredDynamicIds_;
    std::map<std::string, std::unique_ptr<PluginRuntime>> runtimes_;
    std::vector<PluginTarget> targets_;
    uint64_t targetsGen_ = 0;
    std::string lastNoticeText_;
    std::string lastNoticeLevel_;
};

}  // namespace

std::unique_ptr<Feature> makePluginFeature(Shell& shell) { return std::make_unique<PluginFeature>(shell); }

}  // namespace app
