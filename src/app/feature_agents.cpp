// エージェントワークスペース (左パネル "agents"、worktree ごとの並列 CLI エージェント管理)
#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <array>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "app/agents_logic.h"
#include "app/ai_logic.h"
#include "app/ai_service.h"
#include "app/code_timer.h"
#include "app/features.h"
#include "app/session_adapter.h"
#include "app/terminal_service.h"
#include "core/files.h"
#include "core/i18n.h"
#include "core/json.h"
#include "core/text.h"
#include "editor/diff_view.h"
#include "editor/worker.h"
#include "ui/controls.h"

namespace app {

namespace fs = std::filesystem;
namespace theme = ui::theme;

namespace {

constexpr float kPad = 8.0f;
constexpr float kTitleH = 28.0f;
constexpr float kActionBarH = 28.0f;
constexpr UINT kStatusPollMs = 1000;
constexpr UINT kDiffDebounceMs = 800;

std::string statusLabel(AgentStatus s) {
    switch (s) {
        case AgentStatus::Running: return core::tr("動作中");
        case AgentStatus::WaitingInput: return core::tr("入力待ち");
        case AgentStatus::Exited: return core::tr("終了");
    }
    return core::tr("終了");
}

const char* statusCode(AgentStatus s) {
    switch (s) {
        case AgentStatus::Running: return "running";
        case AgentStatus::WaitingInput: return "waiting";
        case AgentStatus::Exited: return "exited";
    }
    return "exited";
}

std::string diffBadge(const AgentDiffStat& d) {
    if (d.files <= 0) return {};
    return std::format("{} (+{}/-{})", d.files, d.added, d.deleted);
}

std::string statusBadgeChar(char st) {
    switch (st) {
        case 'A': return "A";
        case 'D': return "D";
        case 'R': return "R";
        case 'C': return "C";
        case '?': return "?";
        default: return "M";
    }
}

std::string formatPromptTimestamp(std::string_view iso) {
    // "2026-12-16T01:23:45.123Z" -> "2026-12-16 01:23:45"
    if (iso.size() >= 19 && iso[4] == '-' && iso[7] == '-' && (iso[10] == 'T' || iso[10] == ' ')) {
        std::string s(iso.substr(0, 19));
        s[10] = ' ';
        return s;
    }
    return std::string(iso);
}

std::string taskToolDisplay(const AgentTask& t) {
    return t.toolName.empty() ? t.toolId : t.toolName;
}

// ---- 左パネルの UI ----

class AgentsPanel final : public ui::Widget {
public:
    explicit AgentsPanel(HWND parent) : Widget(parent, {.focusable = true}) {}

    std::function<void()> onShown;
    std::function<void()> onNew;
    std::function<void()> onRefresh;
    std::function<void()> onDiff;
    std::function<void()> onHistory;
    std::function<void()> onMerge;
    std::function<void()> onBroadcast;
    std::function<void()> onDiscard;
    std::function<void(const std::string& id, bool focusTerminal)> onSelect;
    std::function<void(const std::string& id, POINT screen)> onContextMenu;

    void setTasks(const std::vector<AgentTask>& tasks, const std::string& selectedId) {
        tasks_ = tasks;
        treeNodes_ = buildAgentTaskTree(tasks_);
        selectedId_ = selectedId;
        ensureList();
        refreshRows();
        invalidate();
    }

    void focusList() {
        ensureList();
        if (list_) list_->focus();
        else focus();
    }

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

        // 1 行目: タスクの数 + 「+」「更新」 (題「エージェント」は左パネルの見出しが出すので、ここでは繰り返さない)
        c.text(core::trf("{} 件のタスク", tasks_.size()), {kPad, 0.0f, std::max(r.w - 64.0f, 0.0f), kTitleH}, theme::textDim);
        drawHeaderButton(c, Btn::New, newBtnRect(r.w), ui::Icon::Add, true);
        drawHeaderButton(c, Btn::Refresh, refreshBtnRect(r.w), ui::Icon::Refresh, true);

        // 2 行目: 操作ボタン
        const AgentTask* sel = selectedTask();
        const bool hasSel = sel != nullptr;
        const bool canHistory = hasSel && hasSessionAdapter(sel->toolId);
        const bool hasAny = !tasks_.empty();
        const auto barRects = actionButtonRects(r.w);
        drawActionButton(c, Btn::Diff, barRects[0], core::tr("差分"), hasSel);
        drawActionButton(c, Btn::History, barRects[1], core::tr("履歴"), canHistory);
        drawActionButton(c, Btn::Merge, barRects[2], core::tr("取り込む"), hasSel);
        drawActionButton(c, Btn::Broadcast, barRects[3], core::tr("配る"), hasAny);
        drawActionButton(c, Btn::Discard, barRects[4], core::tr("捨てる"), hasSel);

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
            if (h != Btn::None && (down == h || down == Btn::None)) trigger(h);
        }
    }

    bool message(UINT m, WPARAM w, LPARAM l, LRESULT& out) override {
        if (m == WM_SHOWWINDOW && w == TRUE) {
            ensureList();
            if (onShown) onShown();
        }
        return Widget::message(m, w, l, out);
    }

private:
    enum class Btn { None, New, Refresh, Diff, History, Merge, Broadcast, Discard };

    void ensureList() {
        if (list_) return;
        list_ = std::make_unique<ui::ListView>(hwnd());
        list_->setEmptyText(core::tr("タスクはありません。\n「+」から作成します"));
        list_->selectionChanged.connect([this](int idx) {
            if (idx < 0 || static_cast<size_t>(idx) >= treeNodes_.size()) return;
            selectedId_ = tasks_[treeNodes_[static_cast<size_t>(idx)].index].id;
            invalidate();
            if (onSelect) onSelect(selectedId_, false);
        });
        list_->activated.connect([this](int idx) {
            if (idx < 0 || static_cast<size_t>(idx) >= treeNodes_.size()) return;
            selectedId_ = tasks_[treeNodes_[static_cast<size_t>(idx)].index].id;
            invalidate();
            if (onSelect) onSelect(selectedId_, true);
        });
        list_->contextMenu.connect([this](int idx, POINT screen) {
            if (idx < 0 || static_cast<size_t>(idx) >= treeNodes_.size()) return;
            selectedId_ = tasks_[treeNodes_[static_cast<size_t>(idx)].index].id;
            list_->select(idx, false);
            invalidate();
            if (onContextMenu) onContextMenu(selectedId_, screen);
        });
        refreshRows();
        layout();
    }

    void refreshRows() {
        if (!list_) return;
        list_->setRows(static_cast<int>(treeNodes_.size()), [this](int i) { return makeRow(i); });
        int selIdx = -1;
        for (size_t i = 0; i < treeNodes_.size(); ++i) {
            if (tasks_[treeNodes_[i].index].id == selectedId_) {
                selIdx = static_cast<int>(i);
                break;
            }
        }
        list_->select(selIdx, false);
    }

    ui::Row makeRow(int i) const {
        const AgentTaskTreeNode& node = treeNodes_[static_cast<size_t>(i)];
        const AgentTask& t = tasks_[node.index];
        ui::Row r;
        r.depth = node.depth;
        switch (t.status) {
            case AgentStatus::Running:
                r.icon = ui::Icon::Play;
                r.iconColor = theme::ok;
                break;
            case AgentStatus::WaitingInput:
                r.icon = ui::Icon::Info;
                r.iconColor = theme::warning;
                break;
            case AgentStatus::Exited:
                r.icon = ui::Icon::Stop;
                r.iconColor = theme::textDim;
                break;
        }
        r.text = node.depth > 0 ? ("↳ " + t.name) : t.name;
        const std::string tool = taskToolDisplay(t);
        r.detail = tool + " · " + statusLabel(t.status);
        r.right = diffBadge(t.diff);
        return r;
    }

    const AgentTask* selectedTask() const {
        auto it = std::ranges::find_if(tasks_, [&](const AgentTask& t) { return t.id == selectedId_; });
        return it == tasks_.end() ? nullptr : &*it;
    }

    bool hasSelectedTask() const { return selectedTask() != nullptr; }

    static ui::Rect newBtnRect(float w) { return {std::max(w - 52.0f, 0.0f), 3.0f, 22.0f, 22.0f}; }
    static ui::Rect refreshBtnRect(float w) { return {std::max(w - 28.0f, 0.0f), 3.0f, 22.0f, 22.0f}; }

    static std::array<ui::Rect, 5> actionButtonRects(float w) {
        const float avail = std::max(w - kPad * 2.0f - 16.0f, 0.0f);
        const float bw = avail / 5.0f;
        const float y = kTitleH + 2.0f;
        const float h = kActionBarH - 6.0f;
        return {
            ui::Rect{kPad, y, bw, h},
            ui::Rect{kPad + (bw + 4.0f) * 1.0f, y, bw, h},
            ui::Rect{kPad + (bw + 4.0f) * 2.0f, y, bw, h},
            ui::Rect{kPad + (bw + 4.0f) * 3.0f, y, bw, h},
            ui::Rect{kPad + (bw + 4.0f) * 4.0f, y, bw, h},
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
        if (refreshBtnRect(w).contains(x, y)) return Btn::Refresh;
        const auto bars = actionButtonRects(w);
        if (bars[0].contains(x, y)) return Btn::Diff;
        if (bars[1].contains(x, y)) return Btn::History;
        if (bars[2].contains(x, y)) return Btn::Merge;
        if (bars[3].contains(x, y)) return Btn::Broadcast;
        if (bars[4].contains(x, y)) return Btn::Discard;
        return Btn::None;
    }

    void trigger(Btn b) {
        switch (b) {
            case Btn::New:
                if (onNew) onNew();
                break;
            case Btn::Refresh:
                if (onRefresh) onRefresh();
                break;
            case Btn::Diff:
                if (hasSelectedTask() && onDiff) onDiff();
                break;
            case Btn::History:
                // 未対応の道具でも理由を知らせるため onHistory へ渡す
                if (hasSelectedTask() && onHistory) onHistory();
                break;
            case Btn::Merge:
                if (hasSelectedTask() && onMerge) onMerge();
                break;
            case Btn::Broadcast:
                if (!tasks_.empty() && onBroadcast) onBroadcast();
                break;
            case Btn::Discard:
                if (hasSelectedTask() && onDiscard) onDiscard();
                break;
            case Btn::None: break;
        }
    }

    std::unique_ptr<ui::ListView> list_;
    std::vector<AgentTask> tasks_;
    std::vector<AgentTaskTreeNode> treeNodes_;
    std::string selectedId_;
    Btn hover_ = Btn::None;
    Btn pressed_ = Btn::None;
};

// ---- AgentsFeature ----

class AgentsFeature final : public Feature {
public:
    explicit AgentsFeature(Shell& shell)
        : shell_(shell),
          panel_(shell.leftParent()),
          statusTimer_([this] { pollStatuses(); }),
          diffDebounce_([this] { refreshStats(); }) {
        panel_.onShown = [this] {
            panelOpened_ = true;
            refreshStats();
        };
        panel_.onNew = [this] { cmdNew(); };
        panel_.onRefresh = [this] { refreshStats(); };
        panel_.onDiff = [this] { cmdDiff(); };
        panel_.onHistory = [this] { cmdHistory(); };
        panel_.onMerge = [this] { cmdMerge(); };
        panel_.onBroadcast = [this] { cmdBroadcast(); };
        panel_.onDiscard = [this] { cmdDiscard(); };
        panel_.onSelect = [this](const std::string& id, bool focusTerminal) { selectTask(id, focusTerminal); };
        panel_.onContextMenu = [this](const std::string& id, POINT screen) { showTaskMenu(id, screen); };

        LeftPanel lp;
        lp.id = "agents";
        lp.title = core::tr("エージェント");
        lp.icon = ui::Icon::Agents;
        lp.hwnd = panel_.hwnd();
        lp.focus = [this] { panel_.focusList(); };
        shell_.addLeft(std::move(lp));

        addCommands();

        // 保存されたタスクを復元 (ターミナルは開き直さない)
        tasks_ = deserializeAgentTasks(shell_.saved()["agents"]);
        if (!tasks_.empty()) {
            selectedId_ = tasks_.front().id;
            syncMcpFolders();
            syncUi();
        }

        if (shell_.terminal) {
            shell_.terminal->output.connect([this](const std::string& tid) { onTerminalOutput(tid); });
            shell_.terminal->closed.connect([this](const std::string& tid) { onTerminalClosed(tid); });
        }
        shell_.windowActivated.connect([this](bool active) {
            if (active && panelOpened_ && !tasks_.empty()) scheduleDiffRefresh();
        });

        shell_.addTestState("agents", [this] { return testState(); });
        shell_.addTestOp("agents", [this](const json::Value& v) { return testOp(v); });
    }

    ~AgentsFeature() override {
        *alive_ = false;
        statusTimer_.stop();
        diffDebounce_.stop();
        // 開いている差分タブを片付ける
        auto tabs = std::move(diffTabs_);
        diffTabs_.clear();
        for (auto& [tabId, view] : tabs) {
            shell_.removeTab(tabId);
            view.reset();
        }
    }

private:
    void addCommands() {
        const auto hasFolder = [this] { return !shell_.root().empty(); };
        const auto hasTask = [this] { return activeTask() != nullptr; };
        const auto hasAnyTask = [this] { return !tasks_.empty(); };
        const auto canResume = [this] {
            const AgentTask* t = activeTask();
            return t != nullptr && !isTaskAlive(*t);
        };
        const auto canHistory = [this] {
            const AgentTask* t = activeTask();
            return t != nullptr && hasSessionAdapter(t->toolId);
        };

        auto add = [this](const char* id, const char* title, std::function<void()> run, std::function<bool()> enabled) {
            shell_.commands().add({id, title, {}, std::move(run), std::move(enabled), false, Focus::Other, Group::Ai});
        };

        add("agents.panel", core::tr("エージェント"), [this] { togglePanel(); }, hasFolder);
        add("agents.new", core::tr("新しいエージェントのタスク…"), [this] { cmdNew(); }, hasFolder);
        add("agents.history", core::tr("会話の履歴…"), [this] { cmdHistory(); }, canHistory);
        add("agents.diff", core::tr("差分を見る"), [this] { cmdDiff(); }, hasTask);
        add("agents.merge", core::tr("取り込む"), [this] { cmdMerge(); }, hasTask);
        add("agents.discard", core::tr("捨てる"), [this] { cmdDiscard(); }, hasTask);
        add("agents.broadcast", core::tr("指示を配る…"), [this] { cmdBroadcast(); }, hasAnyTask);
        add("agents.resume", core::tr("再開"), [this] { cmdResume(); }, canResume);
        add("agents.openFolder", core::tr("worktree のフォルダーを開く"), [this] { cmdOpenFolder(); }, hasTask);
    }

    void togglePanel() {
        if (shell_.activeLeft() == "agents") shell_.hideLeft();
        else shell_.showLeft("agents", true);
    }

    core::Environment searchEnv() const {
        if (const project::Project* p = shell_.project()) return p->environment();
        return core::currentEnvironment();
    }

    AgentTask* findTask(const std::string& id) {
        auto it = std::ranges::find_if(tasks_, [&](const AgentTask& t) { return t.id == id; });
        return it == tasks_.end() ? nullptr : &*it;
    }

    const AgentTask* findTask(const std::string& id) const {
        auto it = std::ranges::find_if(tasks_, [&](const AgentTask& t) { return t.id == id; });
        return it == tasks_.end() ? nullptr : &*it;
    }

    AgentTask* findTaskByTerminal(const std::string& tid) {
        if (tid.empty()) return nullptr;
        auto it = std::ranges::find_if(tasks_, [&](const AgentTask& t) { return t.terminalId == tid; });
        return it == tasks_.end() ? nullptr : &*it;
    }

    AgentTask* activeTask() {
        if (AgentTask* t = findTask(selectedId_)) return t;
        return tasks_.empty() ? nullptr : &tasks_.front();
    }

    const AgentTask* activeTask() const {
        if (const AgentTask* t = findTask(selectedId_)) return t;
        return tasks_.empty() ? nullptr : &tasks_.front();
    }

    bool isTaskAlive(const AgentTask& t) const {
        return shell_.terminal && !t.terminalId.empty() && shell_.terminal->alive(t.terminalId);
    }

    void saveTasks() { shell_.saved().set("agents", serializeAgentTasks(tasks_)); }

    void syncMcpFolders() {
        if (!shell_.ai) return;
        std::vector<fs::path> folders;
        std::error_code ec;
        for (const auto& t : tasks_) {
            if (!t.worktree.empty() && fs::exists(t.worktree, ec)) {
                folders.push_back(t.worktree);
            }
        }
        shell_.ai->setExtraWorkspaceFolders(std::move(folders));
    }

    void syncUi() {
        int waiting = 0;
        bool anyAlive = false;
        const uint64_t now = GetTickCount64();
        for (auto& t : tasks_) {
            const bool alive = isTaskAlive(t);
            const uint64_t lastOut = alive ? shell_.terminal->lastOutputMs(t.terminalId) : 0;
            t.status = computeAgentStatus(alive, lastOut, now);
            if (alive) anyAlive = true;
            if (t.status == AgentStatus::WaitingInput) ++waiting;
        }
        if (anyAlive) {
            if (!statusTimerRunning_) {
                statusTimerRunning_ = true;
                statusTimer_.start(kStatusPollMs);
            }
        } else {
            statusTimerRunning_ = false;
            statusTimer_.stop();
        }
        shell_.setLeftBadge("agents", waiting > 0 ? std::to_string(waiting) : std::string());
        panel_.setTasks(tasks_, selectedId_);
        shell_.refreshCommands();
    }

    void pollStatuses() {
        statusTimerRunning_ = false;
        bool changed = false;
        bool anyAlive = false;
        int waiting = 0;
        const uint64_t now = GetTickCount64();
        for (auto& t : tasks_) {
            const bool alive = isTaskAlive(t);
            if (alive) anyAlive = true;
            const uint64_t lastOut = alive ? shell_.terminal->lastOutputMs(t.terminalId) : 0;
            const AgentStatus next = computeAgentStatus(alive, lastOut, now);
            if (next != t.status) {
                t.status = next;
                changed = true;
            }
            if (t.status == AgentStatus::WaitingInput) ++waiting;
        }
        shell_.setLeftBadge("agents", waiting > 0 ? std::to_string(waiting) : std::string());
        if (changed) {
            panel_.setTasks(tasks_, selectedId_);
        }
        if (anyAlive) {
            statusTimerRunning_ = true;
            statusTimer_.start(kStatusPollMs);
        }
    }

    void onTerminalOutput(const std::string& tid) {
        AgentTask* t = findTaskByTerminal(tid);
        if (!t) return;
        const bool wasWaiting = (t->status != AgentStatus::Running);
        t->status = AgentStatus::Running;
        if (wasWaiting) syncUi();
        if (panelOpened_) scheduleDiffRefresh();
    }

    void onTerminalClosed(const std::string& tid) {
        AgentTask* t = findTaskByTerminal(tid);
        if (!t) return;
        t->terminalId.clear();
        t->status = AgentStatus::Exited;
        syncUi();
    }

    void selectTask(const std::string& id, bool focusTerminal) {
        selectedId_ = id;
        AgentTask* t = findTask(id);
        if (!t) return;
        if (isTaskAlive(*t) && shell_.terminal) {
            shell_.terminal->activate(t->terminalId, focusTerminal);
        }
        shell_.refreshCommands();
    }

    void showTaskMenu(const std::string& id, POINT screen) {
        selectedId_ = id;
        const AgentTask* t = findTask(id);
        if (!t) return;
        const bool alive = isTaskAlive(*t);
        const bool canHist = hasSessionAdapter(t->toolId);
        const std::string histLabel =
            canHist ? std::string(core::tr("会話の履歴…"))
                    : (std::string(core::tr("会話の履歴…")) + " — " +
                       core::trf("{} の会話の分岐には、まだ対応していません", taskToolDisplay(*t)));
        std::vector<ui::MenuItem> items = {
            {histLabel, [this] { cmdHistory(); }, canHist},
            {core::tr("差分を見る"), [this] { cmdDiff(); }, true},
            {core::tr("取り込む"), [this] { cmdMerge(); }, true},
            {core::tr("指示を配る…"), [this] { cmdBroadcast(); }, true},
            {core::tr("再開"), [this] { cmdResume(); }, !alive},
            {core::tr("worktree のフォルダーを開く"), [this] { cmdOpenFolder(); }, true},
            {},
            {core::tr("捨てる"), [this] { cmdDiscard(); }, true},
        };
        ui::popupMenu(shell_.hwnd(), screen, items);
    }

    void scheduleDiffRefresh() { diffDebounce_.start(kDiffDebounceMs); }

    void refreshStats() {
        if (tasks_.empty() || shell_.root().empty() || !shell_.trusted()) return;
        struct Query {
            std::string id;
            fs::path worktree;
            std::string baseBranch;
        };
        std::vector<Query> queries;
        queries.reserve(tasks_.size());
        for (const auto& t : tasks_) {
            queries.push_back({t.id, t.worktree, t.baseBranch});
        }
        const core::Environment env = searchEnv();
        const std::weak_ptr<bool> alive = alive_;
        worker_.add([queries = std::move(queries), env, post = shell_.post(), alive, this] {
            const fs::path gitExe = findGitExe(env);
            if (gitExe.empty()) return;
            std::vector<std::pair<std::string, WorktreeSummary>> results;
            results.reserve(queries.size());
            for (const auto& q : queries) {
                results.emplace_back(q.id, queryWorktreeSummary(gitExe, q.worktree, q.baseBranch));
            }
            post([this, alive, results = std::move(results)] {
                if (alive.expired()) return;
                for (const auto& [id, s] : results) {
                    if (!s.ok) continue;
                    if (AgentTask* t = findTask(id)) {
                        t->diff = s.diff;
                        t->hasUncommitted = s.hasUncommitted;
                        t->uncommittedFiles = s.uncommittedFiles;
                        t->aheadCommits = s.aheadCommits;
                    }
                }
                syncUi();
            });
        });
    }

    void showErrorNotice(const std::string& msg) {
        shell_.editor().showNotice({"agents", msg, theme::error, {}, nullptr});
    }

    void showInfoNotice(const std::string& msg) {
        shell_.editor().showNotice({"agents", msg, theme::info, {}, nullptr});
    }

    void showWarningNotice(const std::string& msg) {
        shell_.editor().showNotice({"agents", msg, theme::warning, {}, nullptr});
    }

    bool restricted() {
        if (shell_.root().empty() || shell_.trusted()) return false;
        showWarningNotice(core::tr("制限モードでは使えません"));
        return true;
    }

    // ---- 新しいエージェントのタスク ----

    void cmdNew() {
        if (restricted()) return;
        if (shell_.root().empty()) {
            showErrorNotice(core::tr("フォルダーを開いてからエージェントのタスクを作成してください"));
            return;
        }
        const fs::path folder = shell_.root();
        const core::Environment env = searchEnv();
        const std::weak_ptr<bool> alive = alive_;
        ++busyCount_;
        worker_.add([folder, env, post = shell_.post(), alive, this] {
            GitRepoInfo info = queryGitRepoInfo(folder, env);
            post([this, alive, info = std::move(info), env]() mutable {
                if (alive.expired()) return;
                --busyCount_;
                if (!info.gitFound) {
                    showErrorNotice(core::tr("git が見つかりません。Git をインストールしてから試してください"));
                    return;
                }
                if (!info.isRepo) {
                    showErrorNotice(core::tr("このフォルダーは Git リポジトリではないため、エージェントのタスクを作れません"));
                    return;
                }
                if (info.branches.empty()) {
                    showErrorNotice(core::tr("最初のコミットがないため、ブランチを作成できません"));
                    return;
                }
                promptNewTaskName(std::move(info), env);
            });
        });
    }

    void promptNewTaskName(GitRepoInfo info, core::Environment env) {
        const auto raw = ui::prompt(shell_.hwnd(), core::tr("新しいエージェントのタスク名"), "");
        if (!raw) return;
        const std::string sanitized = sanitizeAgentName(*raw);
        if (sanitized.empty()) {
            showWarningNotice(core::tr("有効なタスク名を入力してください"));
            return;
        }

        // 元にするブランチを選択
        std::vector<ui::PickItem> branchItems;
        branchItems.reserve(info.branches.size());
        for (const auto& b : info.branches) {
            ui::PickItem item;
            item.text = b;
            item.icon = ui::Icon::Git;
            if (b == info.currentBranch) item.detail = core::tr("現在のブランチ");
            branchItems.push_back(std::move(item));
        }

        ui::PickOptions opts;
        opts.placeholder = core::tr("元にするブランチを選択");
        opts.selected = 0;
        ui::pick(shell_.hwnd(), std::move(branchItems), std::move(opts),
                 [this, info = std::move(info), env = std::move(env), sanitized](int idx) mutable {
                     if (idx < 0 || static_cast<size_t>(idx) >= info.branches.size()) return;
                     const std::string baseBranch = info.branches[static_cast<size_t>(idx)];
                     pickNewTaskTool(std::move(info), std::move(env), sanitized, baseBranch);
                 });
    }

    void pickNewTaskTool(GitRepoInfo info, core::Environment env, std::string rawName, std::string baseBranch) {
        struct ToolOption {
            std::string id;
            std::string name;
            std::string command;
            std::string detail;
        };
        std::vector<ToolOption> options;
        for (const auto& d : detectAiTools(env)) {
            options.push_back({d.id, d.displayName, d.id, core::pathUtf8(d.path)});
        }
        options.push_back({"shell", core::tr("シェルだけ"), "", core::tr("コマンドを実行せずシェルだけを開く")});

        std::vector<ui::PickItem> items;
        items.reserve(options.size());
        for (const auto& opt : options) {
            ui::PickItem pi;
            pi.text = opt.name;
            pi.detail = opt.detail;
            pi.icon = opt.id == "shell" ? ui::Icon::Terminal : ui::Icon::Agents;
            items.push_back(std::move(pi));
        }

        ui::PickOptions opts;
        opts.placeholder = core::tr("使用する道具を選択");
        opts.selected = 0;
        ui::pick(shell_.hwnd(), std::move(items), std::move(opts),
                 [this, info = std::move(info), env = std::move(env), rawName = std::move(rawName),
                  baseBranch = std::move(baseBranch), options = std::move(options)](int idx) mutable {
                     if (idx < 0 || static_cast<size_t>(idx) >= options.size()) return;
                     const auto& opt = options[static_cast<size_t>(idx)];
                     createWorktreeTask(info.root, info.branches, env, rawName, baseBranch, opt.id, opt.name, opt.command);
                 });
    }

    void createWorktreeTask(const fs::path& repoRoot,
                            const std::vector<std::string>& existingBranches,
                            const core::Environment& env,
                            const std::string& rawName,
                            const std::string& baseBranch,
                            const std::string& toolId,
                            const std::string& toolName,
                            const std::string& toolCommand) {
        std::vector<std::string> existingNames;
        existingNames.reserve(tasks_.size());
        for (const auto& t : tasks_) existingNames.push_back(t.name);

        const auto [chosenName, worktreePath] =
            allocateAgentNameAndWorktree(repoRoot, rawName, existingNames, existingBranches);
        if (chosenName.empty() || worktreePath.empty()) {
            showErrorNotice(core::tr("worktree のパスを決められませんでした"));
            return;
        }
        const std::string branch = agentBranchName(chosenName);
        const std::weak_ptr<bool> alive = alive_;
        ++busyCount_;
        worker_.add([repoRoot, branch, worktreePath, baseBranch, chosenName, toolId, toolName, toolCommand, env,
                     post = shell_.post(), alive, this] {
            const fs::path gitExe = findGitExe(env);
            const GitCmdResult res = gitCreateWorktree(gitExe, repoRoot, branch, worktreePath, baseBranch);
            post([this, alive, res, chosenName, branch, baseBranch, worktreePath, toolId, toolName, toolCommand] {
                if (alive.expired()) return;
                --busyCount_;
                if (!res.ok()) {
                    showErrorNotice(core::trf("worktree を作成できませんでした: {}", res.combinedOutput()));
                    return;
                }
                AgentTask task;
                task.id = "agent-" + std::to_string(++nextId_) + "-" + chosenName;
                task.name = chosenName;
                task.branch = branch;
                task.baseBranch = baseBranch;
                task.worktree = worktreePath;
                task.toolId = toolId;
                task.toolName = toolName;
                task.toolCommand = toolCommand;

                if (shell_.terminal) {
                    task.terminalId = shell_.terminal->create(task.name, task.worktree, task.toolCommand, {}, true);
                }
                const std::string newId = task.id;
                tasks_.push_back(std::move(task));
                selectedId_ = newId;
                saveTasks();
                syncMcpFolders();
                shell_.showLeft("agents", false);
                syncUi();
                refreshStats();
            });
        });
    }

    // ---- 会話の履歴・分岐 (history / fork) ----

    void cmdHistory() {
        if (restricted()) return;
        const AgentTask* t = activeTask();
        if (!t) return;
        const AgentTask snapshot = *t;
        if (!hasSessionAdapter(snapshot.toolId)) {
            showInfoNotice(core::trf("{} の会話の分岐には、まだ対応していません", taskToolDisplay(snapshot)));
            return;
        }
        const std::weak_ptr<bool> alive = alive_;
        ++busyCount_;
        worker_.add([snapshot, post = shell_.post(), alive, this] {
            auto adapter = createSessionAdapter(snapshot.toolId);
            SessionListResult listRes;
            if (adapter) {
                listRes = adapter->listSessions(snapshot.worktree);
            } else {
                listRes.error = core::trf("{} の会話の分岐には、まだ対応していません", taskToolDisplay(snapshot));
            }
            post([this, alive, snapshot, listRes = std::move(listRes)]() mutable {
                if (alive.expired()) return;
                --busyCount_;
                if (!listRes.ok) {
                    showErrorNotice(listRes.error);
                    return;
                }
                if (listRes.sessions.empty()) {
                    showInfoNotice(core::tr("この作業フォルダーには会話の履歴がありません"));
                    return;
                }
                if (listRes.sessions.size() == 1) {
                    loadSessionPrompts(snapshot, listRes.sessions.front());
                    return;
                }
                std::vector<ui::PickItem> items;
                items.reserve(listRes.sessions.size());
                for (const auto& s : listRes.sessions) {
                    ui::PickItem pi;
                    pi.text = s.title;
                    pi.detail = s.updatedText;
                    pi.right = core::trf("{} 件の発言", s.promptCount);
                    pi.icon = ui::Icon::Agents;
                    items.push_back(std::move(pi));
                }
                ui::PickOptions opts;
                opts.placeholder = core::tr("会話を選択");
                opts.selected = 0;
                ui::pick(shell_.hwnd(), std::move(items), std::move(opts),
                         [this, snapshot, sessions = std::move(listRes.sessions)](int idx) {
                             if (idx < 0 || static_cast<size_t>(idx) >= sessions.size()) return;
                             loadSessionPrompts(snapshot, sessions[static_cast<size_t>(idx)]);
                         });
            });
        });
    }

    void loadSessionPrompts(const AgentTask& snapshot, const SessionSummary& session) {
        const std::weak_ptr<bool> alive = alive_;
        ++busyCount_;
        worker_.add([snapshot, sessionId = session.id, post = shell_.post(), alive, this] {
            auto adapter = createSessionAdapter(snapshot.toolId);
            SessionPromptsResult res;
            if (adapter) {
                // worktree のキャッシュを温めてから prompts を読む
                (void)adapter->listSessions(snapshot.worktree);
                res = adapter->prompts(sessionId);
            } else {
                res.error = core::trf("{} の会話の分岐には、まだ対応していません", taskToolDisplay(snapshot));
            }
            post([this, alive, snapshot, sessionId, res = std::move(res)]() mutable {
                if (alive.expired()) return;
                --busyCount_;
                if (!res.ok) {
                    showErrorNotice(res.error);
                    return;
                }
                if (res.prompts.empty()) {
                    showInfoNotice(core::tr("この会話には利用者の発言がありません"));
                    return;
                }
                // 新しいものを上に並べる
                std::reverse(res.prompts.begin(), res.prompts.end());
                std::vector<ui::PickItem> items;
                items.reserve(res.prompts.size());
                for (const auto& p : res.prompts) {
                    ui::PickItem pi;
                    pi.text = p.text;
                    pi.detail = formatPromptTimestamp(p.timestamp);
                    pi.right = core::tr("ここから分岐");
                    pi.icon = ui::Icon::Agents;
                    items.push_back(std::move(pi));
                }
                ui::PickOptions opts;
                opts.placeholder = core::tr("分岐する発言を選択（この発言の直前まで引き継ぎます）");
                opts.selected = 0;
                ui::pick(shell_.hwnd(), std::move(items), std::move(opts),
                         [this, snapshot, sessionId, prompts = std::move(res.prompts)](int idx) {
                             if (idx < 0 || static_cast<size_t>(idx) >= prompts.size()) return;
                             promptForkFromMessage(snapshot, sessionId, prompts[static_cast<size_t>(idx)]);
                         });
            });
        });
    }

    void promptForkFromMessage(const AgentTask& parentTask,
                               const std::string& sessionId,
                               const SessionPrompt& chosenPrompt) {
        const fs::path folder = shell_.root();
        const core::Environment env = searchEnv();
        const std::weak_ptr<bool> alive = alive_;
        ++busyCount_;
        worker_.add([parentTask, sessionId, chosenPrompt, folder, env, post = shell_.post(), alive, this] {
            GitRepoInfo repo = queryGitRepoInfo(folder, env);
            post([this, alive, parentTask, sessionId, chosenPrompt, repo = std::move(repo), env]() mutable {
                if (alive.expired()) return;
                --busyCount_;
                if (!repo.gitFound || !repo.isRepo) {
                    showErrorNotice(core::tr("Git リポジトリが見つかりません"));
                    return;
                }
                std::vector<std::string> existingNames;
                existingNames.reserve(tasks_.size());
                for (const auto& t : tasks_) existingNames.push_back(t.name);

                const std::string defaultName =
                    defaultForkAgentName(repo.root, parentTask.name, existingNames, repo.branches);
                const auto raw = ui::prompt(shell_.hwnd(), core::tr("分岐したタスクの名前"), defaultName);
                if (!raw) return;
                const std::string sanitized = sanitizeAgentName(*raw);
                if (sanitized.empty()) {
                    showWarningNotice(core::tr("有効なタスク名を入力してください"));
                    return;
                }

                const auto [chosenName, newWorktreePath] =
                    allocateAgentNameAndWorktree(repo.root, sanitized, existingNames, repo.branches);
                if (chosenName.empty() || newWorktreePath.empty()) {
                    showErrorNotice(core::tr("worktree のパスを決められませんでした"));
                    return;
                }
                const std::string newBranch = agentBranchName(chosenName);
                runForkTask(repo.root, env, parentTask, sessionId, chosenPrompt, chosenName, newBranch, newWorktreePath);
            });
        });
    }

    void runForkTask(const fs::path& repoRoot,
                     const core::Environment& env,
                     const AgentTask& parentTask,
                     const std::string& sessionId,
                     const SessionPrompt& chosenPrompt,
                     const std::string& chosenName,
                     const std::string& newBranch,
                     const fs::path& newWorktreePath) {
        const std::weak_ptr<bool> alive = alive_;
        ++busyCount_;
        worker_.add([repoRoot, env, parentTask, sessionId, chosenPrompt, chosenName, newBranch, newWorktreePath,
                     post = shell_.post(), alive, this] {
            const fs::path gitExe = findGitExe(env);
            const GitCmdResult wtRes =
                gitCreateWorktreeFromCurrentState(gitExe, repoRoot, parentTask.worktree, newBranch, newWorktreePath);
            if (!wtRes.ok()) {
                post([this, alive, msg = wtRes.combinedOutput()] {
                    if (alive.expired()) return;
                    --busyCount_;
                    showErrorNotice(core::trf("worktree を作成できませんでした: {}", msg));
                });
                return;
            }

            auto adapter = createSessionAdapter(parentTask.toolId);
            SessionForkResult forkRes;
            std::string resumeCmd;
            if (adapter) {
                (void)adapter->listSessions(parentTask.worktree);
                forkRes = adapter->fork(sessionId, chosenPrompt.uuid, newWorktreePath);
                if (forkRes.ok) {
                    resumeCmd = adapter->resumeCommand(forkRes.newSessionId);
                }
            } else {
                forkRes.error = core::trf("{} の会話の分岐には、まだ対応していません", taskToolDisplay(parentTask));
            }

            if (!forkRes.ok) {
                // 会話の分岐に失敗した場合は、作ったばかりの worktree とブランチを片付ける
                (void)gitRemoveWorktreeAndBranch(gitExe, repoRoot, newWorktreePath, newBranch);
                post([this, alive, err = forkRes.error] {
                    if (alive.expired()) return;
                    --busyCount_;
                    showErrorNotice(core::trf("分岐に失敗しました: {}", err));
                });
                return;
            }

            post([this, alive, parentTask, chosenPrompt, chosenName, newBranch, newWorktreePath,
                  newSessionId = forkRes.newSessionId, resumeCmd] {
                if (alive.expired()) return;
                --busyCount_;

                AgentTask child;
                child.id = "agent-" + std::to_string(++nextId_) + "-" + chosenName;
                child.name = chosenName;
                child.branch = newBranch;
                child.baseBranch = parentTask.baseBranch;
                child.worktree = newWorktreePath;
                child.toolId = parentTask.toolId;
                child.toolName = parentTask.toolName;
                child.toolCommand = resumeCmd;
                child.parentName = parentTask.name;
                child.forkedPrompt = truncateSessionText(chosenPrompt.text, 80);
                child.sessionId = newSessionId;

                lastResumeCommand_ = resumeCmd;
                const std::string launchCmd = dryRunResume_ ? ("# " + resumeCmd) : resumeCmd;
                if (shell_.terminal) {
                    child.terminalId = shell_.terminal->create(child.name, child.worktree, launchCmd, {}, true);
                }
                const std::string newId = child.id;
                tasks_.push_back(std::move(child));
                selectedId_ = newId;
                saveTasks();
                syncMcpFolders();
                shell_.showLeft("agents", false);
                syncUi();
                refreshStats();
                showInfoNotice(core::trf("タスク「{}」を分岐しました", chosenName));
            });
        });
    }

    // ---- 差分を見る ----

    void cmdDiff() {
        if (restricted()) return;
        const AgentTask* t = activeTask();
        if (!t) return;
        const AgentTask snapshot = *t;
        const core::Environment env = searchEnv();
        const std::weak_ptr<bool> alive = alive_;
        ++busyCount_;
        worker_.add([snapshot, env, post = shell_.post(), alive, this] {
            const fs::path gitExe = findGitExe(env);
            WorktreeChangedFiles changed = queryWorktreeChangedFiles(gitExe, snapshot.worktree, snapshot.baseBranch);
            post([this, alive, snapshot, changed = std::move(changed), env]() mutable {
                if (alive.expired()) return;
                --busyCount_;
                if (!changed.ok) {
                    showErrorNotice(core::trf("差分を取得できませんでした: {}", changed.error));
                    return;
                }
                if (changed.files.empty()) {
                    showInfoNotice(core::tr("変更はありません"));
                    return;
                }
                std::vector<ui::PickItem> items;
                items.reserve(changed.files.size());
                for (const auto& f : changed.files) {
                    ui::PickItem pi;
                    pi.text = f.path;
                    pi.right = statusBadgeChar(f.status);
                    if (!f.oldPath.empty()) pi.detail = f.oldPath + " -> " + f.path;
                    pi.fileIcon = ui::fileKindOf(core::pathFromUtf8(f.path));
                    items.push_back(std::move(pi));
                }
                ui::PickOptions opts;
                opts.placeholder = core::trf("{} の変更されたファイルを選択", snapshot.name);
                opts.selected = 0;
                ui::pick(shell_.hwnd(), std::move(items), std::move(opts),
                         [this, snapshot, mergeBase = changed.mergeBase, files = std::move(changed.files), env](int idx) {
                             if (idx < 0 || static_cast<size_t>(idx) >= files.size()) return;
                             openDiffTab(snapshot, mergeBase, files[static_cast<size_t>(idx)], env);
                         });
            });
        });
    }

    void openDiffTab(const AgentTask& task,
                     const std::string& mergeBase,
                     const AgentDiffFile& file,
                     const core::Environment& env) {
        const std::weak_ptr<bool> alive = alive_;
        ++busyCount_;
        worker_.add([task, mergeBase, file, env, post = shell_.post(), alive, this] {
            const fs::path gitExe = findGitExe(env);
            std::string leftText;
            std::string rightText;

            if (file.status != 'A' && file.status != '?' && !file.untracked) {
                const std::string oldRel = file.oldPath.empty() ? file.path : file.oldPath;
                leftText = gitShowFileAtCommit(gitExe, task.worktree, mergeBase, oldRel);
            }
            if (file.status != 'D') {
                if (const auto raw = core::readFile(task.worktree / core::pathFromUtf8(file.path))) {
                    rightText = core::ensureUtf8(*raw);
                }
            }

            post([this, alive, task, file, leftText = std::move(leftText), rightText = std::move(rightText)]() mutable {
                if (alive.expired()) return;
                --busyCount_;

                const std::string tabId = "agents.diff:" + task.id + ":" + file.path;
                if (auto it = diffTabs_.find(tabId); it != diffTabs_.end()) {
                    shell_.removeTab(tabId);
                    diffTabs_.erase(it);
                }

                editor::DiffOptions opts;
                opts.leftTitle = (task.baseBranch.empty() ? std::string("BASE") : task.baseBranch) + " — " + file.path;
                opts.rightTitle = task.name + " — " + file.path;
                opts.leftText = std::move(leftText);
                opts.rightText = std::move(rightText);
                opts.editableRight = false;
                opts.showDecisionButtons = false;
                opts.filePath = task.worktree / core::pathFromUtf8(file.path);

                auto view = editor::DiffView::create(shell_.sideParent(), shell_.post(), std::move(opts));
                if (!view) {
                    showErrorNotice(core::tr("差分の画面を作れませんでした"));
                    return;
                }
                editor::DiffView* rawPtr = view.get();
                diffTabs_[tabId] = std::move(view);
                const std::string title = task.name + ": " + file.path;
                shell_.addTab(tabId, title, ui::Icon::Git, rawPtr, [this, tabId] {
                    shell_.removeTab(tabId);
                    diffTabs_.erase(tabId);
                });
                shell_.showTab(tabId, true);
            });
        });
    }

    // ---- 取り込む (merge) ----

    void cmdMerge() {
        if (restricted()) return;
        const AgentTask* t = activeTask();
        if (!t) return;
        const AgentTask snapshot = *t;
        const fs::path folder = shell_.root();
        const core::Environment env = searchEnv();
        const std::weak_ptr<bool> alive = alive_;
        ++busyCount_;
        worker_.add([snapshot, folder, env, post = shell_.post(), alive, this] {
            const GitRepoInfo repo = queryGitRepoInfo(folder, env);
            const fs::path gitExe = findGitExe(env);
            const WorktreeSummary sum = queryWorktreeSummary(gitExe, snapshot.worktree, snapshot.baseBranch);
            post([this, alive, snapshot, repo, sum, env] {
                if (alive.expired()) return;
                --busyCount_;
                if (!repo.gitFound || !repo.isRepo) {
                    showErrorNotice(core::tr("Git リポジトリが見つかりません"));
                    return;
                }
                if (sum.hasUncommitted) {
                    const int choice = ui::confirm(
                        shell_.hwnd(),
                        core::tr("エージェントの変更をコミットしますか"),
                        core::trf("「{}」に未コミットの変更が {} 件あります。取り込む前に worktree でコミットします。",
                                  snapshot.name, sum.uncommittedFiles),
                        {core::tr("コミットして取り込む"), core::tr("キャンセル")});
                    if (choice != 0) return;
                    const std::string defaultMsg = core::trf("{} の変更", snapshot.name);
                    const auto msg = ui::prompt(shell_.hwnd(), core::tr("コミットメッセージ"), defaultMsg);
                    if (!msg || msg->empty()) return;
                    runCommitThenMerge(repo.root, snapshot, *msg, env);
                    return;
                }
                runMergeOnly(repo.root, snapshot, env);
            });
        });
    }

    void runCommitThenMerge(const fs::path& repoRoot,
                            const AgentTask& task,
                            const std::string& message,
                            const core::Environment& env) {
        const std::weak_ptr<bool> alive = alive_;
        ++busyCount_;
        worker_.add([repoRoot, task, message, env, post = shell_.post(), alive, this] {
            const fs::path gitExe = findGitExe(env);
            const GitCmdResult commitRes = gitCommitAll(gitExe, task.worktree, message);
            if (!commitRes.ok()) {
                post([this, alive, commitRes] {
                    if (alive.expired()) return;
                    --busyCount_;
                    showErrorNotice(core::trf("コミットに失敗しました: {}", commitRes.combinedOutput()));
                });
                return;
            }
            const GitMergeResult mergeRes = gitMergeNoFf(gitExe, repoRoot, task.branch);
            post([this, alive, task, mergeRes] {
                if (alive.expired()) return;
                --busyCount_;
                handleMergeResult(task, mergeRes);
            });
        });
    }

    void runMergeOnly(const fs::path& repoRoot, const AgentTask& task, const core::Environment& env) {
        const std::weak_ptr<bool> alive = alive_;
        ++busyCount_;
        worker_.add([repoRoot, task, env, post = shell_.post(), alive, this] {
            const fs::path gitExe = findGitExe(env);
            const GitMergeResult mergeRes = gitMergeNoFf(gitExe, repoRoot, task.branch);
            post([this, alive, task, mergeRes] {
                if (alive.expired()) return;
                --busyCount_;
                handleMergeResult(task, mergeRes);
            });
        });
    }

    void handleMergeResult(const AgentTask& task, const GitMergeResult& res) {
        if (res.ok) {
            showInfoNotice(core::trf("「{}」({}) を現在のブランチに取り込みました", task.name, task.branch));
            refreshStats();
            return;
        }
        if (res.conflicted) {
            showWarningNotice(core::trf(
                "「{}」の取り込みで衝突が発生しました。ソース管理パネルで競合を解決してください", task.name));
            return;
        }
        showErrorNotice(core::trf("取り込みに失敗しました: {}", res.output));
    }

    // ---- 捨てる (discard) ----

    void cmdDiscard() {
        if (restricted()) return;
        const AgentTask* t = activeTask();
        if (!t) return;
        const AgentTask snapshot = *t;
        const fs::path folder = shell_.root();
        const core::Environment env = searchEnv();
        const std::weak_ptr<bool> alive = alive_;
        ++busyCount_;
        worker_.add([snapshot, folder, env, post = shell_.post(), alive, this] {
            const GitRepoInfo repo = queryGitRepoInfo(folder, env);
            const fs::path gitExe = findGitExe(env);
            const WorktreeSummary sum = queryWorktreeSummary(gitExe, snapshot.worktree, snapshot.baseBranch);
            post([this, alive, snapshot, repo, sum, env] {
                if (alive.expired()) return;
                --busyCount_;
                const int choice = ui::confirm(
                    shell_.hwnd(),
                    core::trf("タスク「{}」を捨てますか？", snapshot.name),
                    core::trf("未コミットの変更: {} 件\nコミット数: {} 件\nworktree とブランチ ({}) を削除します。",
                              sum.uncommittedFiles, sum.aheadCommits, snapshot.branch),
                    {core::tr("捨てる"), core::tr("キャンセル")});
                if (choice != 0) return;

                // 先にターミナルを閉じる
                if (AgentTask* cur = findTask(snapshot.id)) {
                    if (shell_.terminal && !cur->terminalId.empty()) {
                        const std::string tid = std::exchange(cur->terminalId, {});
                        shell_.terminal->close(tid);
                    }
                }
                // 関連する差分タブも閉じる
                std::vector<std::string> toClose;
                const std::string prefix = "agents.diff:" + snapshot.id + ":";
                for (const auto& [tabId, _] : diffTabs_) {
                    if (tabId.starts_with(prefix)) toClose.push_back(tabId);
                }
                for (const auto& tabId : toClose) {
                    shell_.removeTab(tabId);
                    diffTabs_.erase(tabId);
                }

                const fs::path repoRoot = repo.isRepo ? repo.root : shell_.root();
                const std::weak_ptr<bool> alive2 = alive_;
                ++busyCount_;
                worker_.add([repoRoot, snapshot, env, post = shell_.post(), alive2, this] {
                    const fs::path gitExe2 = findGitExe(env);
                    const GitDiscardResult res =
                        gitRemoveWorktreeAndBranch(gitExe2, repoRoot, snapshot.worktree, snapshot.branch);
                    post([this, alive2, snapshot, res] {
                        if (alive2.expired()) return;
                        --busyCount_;
                        if (!res.ok) {
                            showErrorNotice(core::trf("タスクの削除に失敗しました: {}", res.output));
                            return;
                        }
                        std::erase_if(tasks_, [&](const AgentTask& item) { return item.id == snapshot.id; });
                        if (selectedId_ == snapshot.id) {
                            selectedId_ = tasks_.empty() ? std::string() : tasks_.front().id;
                        }
                        saveTasks();
                        syncMcpFolders();
                        syncUi();
                    });
                });
            });
        });
    }

    // ---- 指示を配る (broadcast) ----

    void cmdBroadcast() {
        if (restricted()) return;
        std::vector<const AgentTask*> running;
        for (const auto& t : tasks_) {
            if (isTaskAlive(t)) running.push_back(&t);
        }
        if (running.empty()) {
            showWarningNotice(core::tr("動作中のエージェントのタスクがありません"));
            return;
        }

        const auto text = ui::prompt(shell_.hwnd(), core::tr("エージェントへ送る指示"), "");
        if (!text || text->empty()) return;

        struct Target {
            bool all = false;
            std::string taskId;
        };
        std::vector<Target> targets;
        std::vector<ui::PickItem> items;

        targets.push_back({true, {}});
        ui::PickItem allItem;
        allItem.text = core::tr("すべての動作中のタスク");
        allItem.detail = core::trf("{} 件のタスクに送信", running.size());
        allItem.icon = ui::Icon::Agents;
        items.push_back(std::move(allItem));

        for (const AgentTask* t : running) {
            targets.push_back({false, t->id});
            ui::PickItem pi;
            pi.text = t->name;
            pi.detail = t->toolName.empty() ? t->toolId : t->toolName;
            pi.icon = ui::Icon::Terminal;
            items.push_back(std::move(pi));
        }

        ui::PickOptions opts;
        opts.placeholder = core::tr("送信先のタスクを選択");
        opts.selected = 0;
        ui::pick(shell_.hwnd(), std::move(items), std::move(opts),
                 [this, targets = std::move(targets), msg = *text](int idx) {
                     if (idx < 0 || static_cast<size_t>(idx) >= targets.size() || !shell_.terminal) return;
                     const Target& chosen = targets[static_cast<size_t>(idx)];
                     int sent = 0;
                     if (chosen.all) {
                         for (const auto& t : tasks_) {
                             if (isTaskAlive(t) && shell_.terminal->send(t.terminalId, msg, true)) ++sent;
                         }
                     } else if (const AgentTask* t = findTask(chosen.taskId)) {
                         if (isTaskAlive(*t) && shell_.terminal->send(t->terminalId, msg, true)) ++sent;
                     }
                     if (sent > 0) {
                         showInfoNotice(core::trf("{} 件のタスクに指示を送りました", sent));
                     }
                 });
    }

    // ---- 再開 (resume) ----

    void cmdResume() {
        if (restricted()) return;
        AgentTask* t = activeTask();
        if (!t || !shell_.terminal) return;
        if (isTaskAlive(*t)) {
            shell_.terminal->activate(t->terminalId, true);
            return;
        }
        std::error_code ec;
        if (!fs::exists(t->worktree, ec)) {
            showErrorNotice(core::trf("worktree のフォルダーが見つかりません: {}", core::pathUtf8(t->worktree)));
            return;
        }
        t->terminalId = shell_.terminal->create(t->name, t->worktree, t->toolCommand, {}, true);
        syncUi();
    }

    // ---- worktree のフォルダーを開く ----

    void cmdOpenFolder() {
        const AgentTask* t = activeTask();
        if (!t) return;
        std::error_code ec;
        if (!fs::is_directory(t->worktree, ec)) {
            showErrorNotice(core::trf("worktree のフォルダーが見つかりません: {}", core::pathUtf8(t->worktree)));
            return;
        }
        // 末尾に区切りを付ける。無いと、同じ名前の .exe や .bat が横にあるときにそちらが実行される
        const std::wstring folder = (t->worktree / L"").wstring();
        ShellExecuteW(nullptr, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }

    // ---- テストの口 ----

    json::Value testState() const {
        const auto tree = buildAgentTaskTree(tasks_);
        std::vector<int> depthByIdx(tasks_.size(), 0);
        auto rows = json::Value::makeArray();
        for (const auto& node : tree) {
            depthByIdx[node.index] = node.depth;
            auto r = json::Value::makeObject();
            r.set("id", tasks_[node.index].id)
                .set("name", tasks_[node.index].name)
                .set("depth", node.depth);
            rows.push(std::move(r));
        }

        auto arr = json::Value::makeArray();
        int waiting = 0;
        for (size_t i = 0; i < tasks_.size(); ++i) {
            const auto& t = tasks_[i];
            const bool alive = isTaskAlive(t);
            if (t.status == AgentStatus::WaitingInput) ++waiting;
            auto o = json::Value::makeObject();
            o.set("id", t.id)
                .set("name", t.name)
                .set("branch", t.branch)
                .set("baseBranch", t.baseBranch)
                .set("worktree", core::pathUtf8(t.worktree))
                .set("toolId", t.toolId)
                .set("toolName", t.toolName)
                .set("toolCommand", t.toolCommand)
                .set("parentName", t.parentName)
                .set("forkedPrompt", t.forkedPrompt)
                .set("sessionId", t.sessionId)
                .set("depth", depthByIdx[i])
                .set("status", statusCode(t.status))
                .set("terminalId", t.terminalId)
                .set("terminalAlive", alive)
                .set("terminalTail", alive && shell_.terminal ? shell_.terminal->tailText(t.terminalId, 20) : std::string())
                .set("diffFiles", t.diff.files)
                .set("diffAdded", t.diff.added)
                .set("diffDeleted", t.diff.deleted)
                .set("hasUncommitted", t.hasUncommitted)
                .set("uncommittedFiles", t.uncommittedFiles)
                .set("aheadCommits", t.aheadCommits);
            arr.push(std::move(o));
        }
        auto diffs = json::Value::makeArray();
        for (const auto& [tabId, view] : diffTabs_) {
            auto d = json::Value::makeObject();
            d.set("tabId", tabId);
            if (view) d.set("state", view->testState());
            diffs.push(std::move(d));
        }
        return json::Value::makeObject()
            .set("tasks", std::move(arr))
            .set("rows", std::move(rows))
            .set("selected", selectedId_)
            .set("waitingCount", waiting)
            .set("panelOpened", panelOpened_)
            .set("busy", busyCount_ > 0)
            .set("lastResumeCommand", lastResumeCommand_)
            .set("diffTabs", std::move(diffs));
    }

    json::Value testOp(const json::Value& v) {
        const std::string action = v["action"].str();
        if (action == "select") {
            const std::string target = v["name"].str();
            const std::string targetId = v["id"].str();
            for (const auto& t : tasks_) {
                if ((!targetId.empty() && t.id == targetId) || (!target.empty() && t.name == target)) {
                    selectTask(t.id, v["focus"].truthy(false));
                    syncUi();
                    return json::Value::makeObject().set("ok", true).set("id", t.id);
                }
            }
            return json::Value::makeObject().set("error", "task not found");
        }
        if (action == "send") {
            const std::string target = v["name"].str();
            const std::string targetId = v["id"].str();
            const AgentTask* found = nullptr;
            for (const auto& t : tasks_) {
                if ((!targetId.empty() && t.id == targetId) || (!target.empty() && t.name == target)) {
                    found = &t;
                    break;
                }
            }
            if (!found) found = activeTask();
            if (!found || !shell_.terminal || !isTaskAlive(*found)) {
                return json::Value::makeObject().set("error", "terminal not alive");
            }
            const bool ok = shell_.terminal->send(found->terminalId, v["text"].str(), v["enter"].truthy(true));
            return json::Value::makeObject().set("ok", ok);
        }
        if (action == "refresh") {
            refreshStats();
            return json::Value::makeObject().set("ok", true);
        }
        if (action == "setTool") {
            const std::string target = v["name"].str();
            const std::string targetId = v["id"].str();
            for (auto& t : tasks_) {
                if ((!targetId.empty() && t.id == targetId) || (!target.empty() && t.name == target)) {
                    t.toolId = v["toolId"].str(t.toolId);
                    t.toolName = v["toolName"].str(t.toolId);
                    if (v.find("toolCommand")) t.toolCommand = v["toolCommand"].str();
                    saveTasks();
                    syncUi();
                    return json::Value::makeObject().set("ok", true).set("id", t.id);
                }
            }
            return json::Value::makeObject().set("error", "task not found");
        }
        if (action == "setDryRunResume") {
            dryRunResume_ = v["enabled"].truthy(true);
            return json::Value::makeObject().set("ok", true).set("enabled", dryRunResume_);
        }
        return json::Value::makeObject().set("error", "unknown action: " + action);
    }

    Shell& shell_;
    AgentsPanel panel_;
    std::vector<AgentTask> tasks_;
    std::string selectedId_;
    std::string lastResumeCommand_;
    bool dryRunResume_ = false;
    int nextId_ = 0;
    int busyCount_ = 0;
    bool panelOpened_ = false;
    bool statusTimerRunning_ = false;
    Timer statusTimer_;
    Timer diffDebounce_;
    std::map<std::string, std::unique_ptr<editor::DiffView>> diffTabs_;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    editor::Worker worker_;
};

}  // namespace

std::unique_ptr<Feature> makeAgentsFeature(Shell& shell) { return std::make_unique<AgentsFeature>(shell); }

}  // namespace app
