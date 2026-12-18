// Shell の実装。ウィンドウを 1 つ持ち、部品を並べ、キーを配り、状態を保存する
// main_window.cpp: 組み立て、開始と終了 / main_frame.cpp: ウィンドウの手続き、配置、キー / main_commands.cpp: U1 のコマンド
#pragma once
#include <windows.h>

#include <shellapi.h>
#include <wrl/client.h>

#include <map>
#include <optional>

#include "app/chrome.h"
#include "app/discord_presence.h"
#include "app/features.h"
#include "app/file_drop.h"
#include "app/post_queue.h"
#include "app/session_store.h"
#include "app/tree_view.h"
#include "core/files.h"
#include "editor/editor_ex.h"

namespace app {

class MainWindow final : public Shell {
public:
    explicit MainWindow(std::optional<OpenTarget> target, json::Value state, HANDLE instance = nullptr);
    ~MainWindow() override;
    int run();

    HWND hwnd() const override { return hwnd_; }
    core::Post post() const override { return queue_.poster(); }
    Commands& commands() override { return commands_; }
    bool handleKey(const ui::KeyChord& chord) override;
    editor::EditorArea& editor() override { return *editor_; }
    const std::filesystem::path& root() const override { return target_.root; }
    project::Project* project() const override { return project_.get(); }
    bool trusted() const override { return trusted_; }
    FileIndex* files() const override { return files_.get(); }
    json::Value& saved() override { return saved_; }

    HWND leftParent() const override { return left_->hwnd(); }
    void addLeft(LeftPanel p) override;
    void showLeft(const std::string& id, bool focus) override;
    void hideLeft() override;
    std::string activeLeft() const override;
    void setLeftBadge(const std::string& id, const std::string& badge) override;
    void setGitMarks(const std::filesystem::path& root, const std::vector<GitEntry>& entries) override { tree_->setGitMarks(root, entries); }

    HWND panelParent() const override { return panel_->hwnd(); }
    void addPanel(Panel p) override;
    void removePanel(const std::string& id) override { panel_->remove(id); }
    void showPanel(const std::string& id, bool focus) override;
    void hidePanel() override;
    std::string activePanel() const override { return !welcome_ && panelOpen_ && !maximized_ ? panel_->current() : std::string(); }
    void setPanelTitle(const std::string& id, const std::string& title, const std::string& badge) override;
    HWND sideParent() const override { return editor_->hwnd(); }
    void setSide(Side side, ui::Widget* w, std::function<void()> onClose = {}) override;
    void showSide(Side side, bool focus) override;
    std::optional<Side> activeSide() const override;
    bool sideVisible(Side side) const override;
    void setSideTitle(Side side, const std::string& title) override;
    void addTab(std::string id, std::string title, ui::Icon icon, ui::Widget* w, std::function<void()> onClose = {}) override;
    void addDocumentTab(std::string id, std::string title, ui::Icon icon, ui::Widget* w, std::function<void()> onClose = {}) override;
    void removeTab(const std::string& id) override;
    void showTab(const std::string& id, bool focus) override;
    void setTabTitle(const std::string& id, const std::string& title) override;
    bool openInNewWindow(const std::filesystem::path& target) override { return launchWindow(target); }
    void addTerminalEnv(std::function<std::vector<std::pair<std::string, std::string>>()> provider) override;
    std::vector<std::pair<std::string, std::string>> extraTerminalEnv() const override;
    void setChoices(Combo combo, std::vector<Choice> items, const std::string& selected) override;
    void setStatus(StatusSlot slot, const std::string& text, ui::Color color, std::string command) override {
        status_->set(slot, text, color, std::move(command));
    }
    void refreshCommands() override { toolbar_->refresh(); }
    void setBusyCommand(const std::string& id, bool busy) override { toolbar_->setBusyCommand(id, busy); }
    void setProblems(const std::string& source, std::vector<project::Problem> list) override;
    void setProblemCounts(int errors, int warnings) override { status_->setProblems(errors, warnings); }
    std::vector<project::Problem> problems() const override;
    const std::map<std::string, std::vector<project::Problem>>& problemsBySource() const override { return problems_; }
    void addTestState(const std::string& key, std::function<json::Value()> f) override { testStates_[key] = std::move(f); }
    void addTestOp(const std::string& op, std::function<json::Value(const json::Value&)> f) override { testOps_[op] = std::move(f); }

private:
    friend class TestServer;
    static constexpr UINT_PTR kSaveTimer = 1;
    enum class Grip { None, Tree, Panel };

    static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l);
    LRESULT handle(UINT m, WPARAM w, LPARAM l);
    void createFrame();
    json::Value placement() const;
    void initDropTarget();
    void revokeDropTarget();
    DropZone dropZoneAt(POINT screen) const;
    bool canDropTerminal() const;
    bool dropTerminal(const std::vector<std::filesystem::path>& paths);
    void dropOther(const std::vector<std::filesystem::path>& paths);
    void layout();
    void syncBar();
    void onBarPress(const std::string& id);
    void paintGrips(HDC dc);
    Grip gripAt(POINT p) const;
    void dragTo(POINT p);
    int px(float dip) const;

    // キー
    void process(const MSG& m);
    const Command* matchKey(const MSG& m);  // 割り当てがあれば返す。編集の keyFilter が受け取ったら consumed_ を立てる
    void noteShift(const MSG& m);
    std::string focusName() const;
    Focus focusPlace() const;
    void focusEditor();
    void nextArea();

    // 開始と終了
    void startServices();
    void startDiscord();
    void updateDiscord();
    void openProject(const std::filesystem::path& path);
    bool askTrust();
    void trustAndReopen();
    void watchForLoneSource(editor::Document* d);
    void onFilesChanged(const std::vector<std::filesystem::path>& paths);
    void collectSession();
    void saveAll(bool quitting);  // 変わっていれば書く。終了時はウィンドウの位置も
    bool readyToQuit();
    void quit();
    bool launchWindow(const std::filesystem::path& target);
    void relaunch(const std::filesystem::path& target);

    // コマンド
    void addCommands();
    void pickFile();
    void pickCommand();
    void pickRecentFile();
    void pickRecentFolder();
    void openFolderDialog();
    void openFileDialog();
    void saveFileAs();
    std::optional<std::filesystem::path> pickFolderDialog(const std::filesystem::path& initial);
    std::optional<std::filesystem::path> pickSaveFileDialog(const std::filesystem::path& initial);
    void newProject();
    void saveTemplate();
    void goToLine();
    void configureLanguage();
    void configureDiscord();
    void showAppMenu(POINT screen);
    void editorMenu(POINT screen);
    void loadFileColors(const json::Value& state);
    void changeFileColor(ui::FileKind kind, bool reset);
    void applyFileColor(ui::FileKind kind, std::optional<ui::Color> color);
    void updateTitle();
    void updatePosition();

    OpenTarget target_;
    json::Value state_, saved_;
    std::string writtenSession_;  // 最後に書いた内容。同じなら書かない
    PostQueue queue_;
    HWND hwnd_ = nullptr;
    Commands commands_;
    std::unique_ptr<Toolbar> toolbar_;
    std::unique_ptr<ActivityBar> bar_;
    std::unique_ptr<LeftHost> left_;
    std::unique_ptr<TreeView> tree_;
    std::unique_ptr<editor::EditorAreaEx> editor_;
    std::unique_ptr<PanelHost> panel_;
    std::unique_ptr<StatusBar> status_;
    std::unique_ptr<Welcome> welcome_;
    std::unique_ptr<project::Project> project_;
    std::unique_ptr<FileIndex> files_;
    std::unique_ptr<core::DirWatcher> watcher_;
    std::vector<std::unique_ptr<Feature>> features_;
    std::vector<std::function<std::vector<std::pair<std::string, std::string>>()>> terminalEnvProviders_;
    std::map<std::string, std::vector<project::Problem>> problems_;
    std::map<std::string, std::function<json::Value()>> testStates_;
    std::map<std::string, std::function<json::Value(const json::Value&)>> testOps_;
    std::optional<std::filesystem::path> nextTestFolder_;
    std::optional<std::filesystem::path> nextTestSaveFile_;
    HANDLE instance_ = nullptr;
    DiscordMode discordMode_ = DiscordMode::App;
    std::unique_ptr<DiscordPresence> discord_;
    std::unique_ptr<class TestServer> test_;
    Microsoft::WRL::ComPtr<FileDropTarget> dropTarget_;
    bool oleInitialized_ = false;

    float treeWidth_ = 240, panelHeight_ = 280;  // DIP。treeWidth_ はアイコン列を除いた幅
    bool leftOpen_ = true, panelOpen_ = false, maximized_ = false, panelMaximized_ = false;
    RECT treeGrip_{}, panelGrip_{};
    Grip drag_ = Grip::None, hoverGrip_ = Grip::None;
    float dragStartSize_ = 0;
    HWND lastFocus_ = nullptr;
    ULONGLONG shiftUpAt_ = 0;
    bool shiftAlone_ = false, consumed_ = false, quitting_ = false, loneProject_ = false, started_ = false;
    int startupMs_ = -1;
    bool trusted_ = false;
};

}  // namespace app
