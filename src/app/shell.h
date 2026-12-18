// ウィンドウの骨組みが、各機能 (features.h) に見せるもの。機能どうしはこれと *_service.h だけでつながる。すべて UI スレッドで使う。
// 1 プロセス = 1 プロジェクト。別のフォルダを開くときは、自分の exe を新しく起動して自分は閉じる
#pragma once
#include <windows.h>

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "app/commands.h"
#include "app/file_index.h"
#include "app/git_core.h"
#include "core/json.h"
#include "core/post.h"
#include "editor/editor_area.h"
#include "project/project.h"
#include "ui/controls.h"
#include "ui/signal.h"
#include "ui/widget.h"

namespace app {

class AiService;
class BrowserService;
class BuildService;
class LangService;
class PluginService;
class TerminalService;

// 左のパネル 1 つ。hwnd は shell.leftParent() の子として作る。大きさは骨組みが決める
struct LeftPanel {
    std::string id;  // "files" "search" "git"
    std::string title;
    ui::Icon icon = ui::Icon::None;
    HWND hwnd = nullptr;
    std::function<void()> focus;  // 空なら SetFocus(hwnd)
};

// 下のパネルのタブ 1 つ。hwnd は shell.panelParent() の子として作る。大きさは骨組みが決める
struct Panel {
    std::string id;  // "problems" "cmake" "build" "run" "terminal" "debug" "search" "git"
    std::string title;
    int order = 0;  // 左からの順。problems 10, cmake 15, build 20, run 30, terminal 40, debug 50, search 60, git 70
    HWND hwnd = nullptr;
    std::function<void()> focus;   // 空なら SetFocus(hwnd)
    std::function<void()> close;   // あればタブに × を出す。中で removePanel すること
    std::function<std::vector<ui::MenuItem>()> menu;  // 「…」メニューに足すパネル固有の操作
    bool hiddenUntilUsed = false;  // true なら、showPanel されるまでタブを出さない
};

struct Choice {
    std::string id, text, detail;
    bool selectable = true;
};
enum class Combo { Config, Target };
enum class StatusSlot { Project, Clangd, Debug, Git, Ai };  // 行:列、文字コード、改行は骨組みが出す
enum class Side { Asm, Debug, Markdown, Browser };

class Shell {
public:
    virtual ~Shell() = default;

    virtual HWND hwnd() const = 0;
    virtual core::Post post() const = 0;
    virtual Commands& commands() = 0;
    virtual bool handleKey(const ui::KeyChord& chord) = 0;  // Commands に合えば予約して true (WebView のキー横取り用)
    virtual editor::EditorArea& editor() = 0;
    virtual const std::filesystem::path& root() const = 0;  // 最初の画面 (フォルダなし) では空
    virtual project::Project* project() const = 0;          // 最初の描画の後に開く。それまで nullptr
    virtual bool trusted() const = 0;  // root を信頼したか。false の間は、フォルダーの中身で動くもの (プロセスの起動) を始めない
    virtual FileIndex* files() const = 0;                   // 同じく、それまで nullptr
    virtual json::Value& saved() = 0;  // フォルダごとに保存される Object。自分の id をキーにする ("debug" など)。最初から読める

    // ---- 左のパネル ----
    virtual HWND leftParent() const = 0;
    virtual void addLeft(LeftPanel p) = 0;
    virtual void showLeft(const std::string& id, bool focus) = 0;  // 閉じていれば開く
    virtual void hideLeft() = 0;
    virtual std::string activeLeft() const = 0;  // 閉じていれば空
    virtual void setLeftBadge(const std::string& id, const std::string& badge) = 0;
    // エクスプローラーに出す Git の印。root はリポジトリの根、entries の path はそこからの相対。空なら消す
    virtual void setGitMarks(const std::filesystem::path& root, const std::vector<GitEntry>& entries) = 0;

    // ---- 下のパネル ----
    virtual HWND panelParent() const = 0;
    virtual void addPanel(Panel p) = 0;
    virtual void removePanel(const std::string& id) = 0;
    virtual void showPanel(const std::string& id, bool focus) = 0;  // 閉じていれば開く
    virtual void hidePanel() = 0;
    virtual std::string activePanel() const = 0;  // 閉じていれば空
    virtual void setPanelTitle(const std::string& id, const std::string& title, const std::string& badge) = 0;  // badge は件数など

    // ---- 右 (エディターグループのツールタブ) ----
    virtual HWND sideParent() const = 0;
    virtual void setSide(Side side, ui::Widget* w, std::function<void()> onClose = {}) = 0;  // nullptr で外す。持ち主は呼び出し側
    virtual void showSide(Side side, bool focus) = 0;                                        // 登録されていれば前に出す
    virtual std::optional<Side> activeSide() const = 0;                                      // 閉じていれば nullopt
    virtual bool sideVisible(Side side) const = 0;                                           // いずれかのグループで前に出ているか
    virtual void setSideTitle(Side side, const std::string& title) = 0;                      // タブの題を変える

    // ---- 機能が自由に使えるエディターグループのツールタブ ----
    virtual void addTab(std::string id, std::string title, ui::Icon icon, ui::Widget* w, std::function<void()> onClose = {}) = 0;
    virtual void removeTab(const std::string& id) = 0;
    virtual void showTab(const std::string& id, bool focus) = 0;
    // ファイルの表示 (画像など)。addTab と違い、右隣ではなくフォーカス中のグループの前面のタブの次に足す
    virtual void addDocumentTab(std::string id, std::string title, ui::Icon icon, ui::Widget* w, std::function<void()> onClose = {}) = 0;
    virtual void setTabTitle(const std::string& id, const std::string& title) {
        (void)id;
        (void)title;
    }
    virtual bool openInNewWindow(const std::filesystem::path& target) {
        (void)target;
        return false;
    }

    // ---- 内蔵ターミナルに追加する環境変数 ----
    virtual void addTerminalEnv(std::function<std::vector<std::pair<std::string, std::string>>()> provider) = 0;
    virtual std::vector<std::pair<std::string, std::string>> extraTerminalEnv() const = 0;

    // ---- 上と下の表示 ----
    virtual void setChoices(Combo combo, std::vector<Choice> items, const std::string& selected) = 0;
    virtual void setStatus(StatusSlot slot, const std::string& text, ui::Color color = ui::theme::textDim, std::string command = {}) = 0;  // 空なら消す
    virtual void refreshCommands() = 0;  // enabled が変わった (ボタンの色と並びを更新)
    virtual void setBusyCommand(const std::string& id, bool busy) = 0;  // 待ち中のボタンをロード表示にする

    // 足りないものと直し方。project 由来は「CMake」、ほかは「ビルド」パネルに出す (feature_build が problemsChanged を聞いて出す)。
    // source は "project" "clangd" "debugger" など。空の list で消える
    virtual void setProblems(const std::string& source, std::vector<project::Problem> list) = 0;
    virtual void setProblemCounts(int /*errors*/, int /*warnings*/) {}
    virtual std::vector<project::Problem> problems() const = 0;
    virtual const std::map<std::string, std::vector<project::Problem>>& problemsBySource() const = 0;

    // ---- 機能どうしの窓口。それぞれの機能が作られるときに登録する。まだ無ければ nullptr ----
    BuildService* build = nullptr;
    LangService* lang = nullptr;
    BrowserService* browser = nullptr;
    AiService* ai = nullptr;
    TerminalService* terminal = nullptr;
    PluginService* plugins = nullptr;

    // ---- 通知 ----
    ui::Signal<> savingSession;               // セッションを書き出す直前 (saved() に残したいものを入れる)
    ui::Signal<> projectOpened;               // project() が使えるようになった (1 回だけ)
    ui::Signal<> trustGranted;                // 起動の後に trusted() が true になった (1 回だけ。信頼しなければ出ない)
    ui::Signal<project::State> projectState;  // project::Events::onState をそのまま
    ui::Signal<project::OutputKind, std::string> projectOutput;  // project::Events::onOutput をそのまま
    ui::Signal<std::vector<std::filesystem::path>> filesChanged;  // root 以下。空なら全部見直す
    ui::Signal<Combo, std::string> chosen;                        // ツールバーで選ばれた id
    ui::Signal<const project::BuildResult&> buildFinished;        // feature_build が出す
    ui::Signal<> problemsChanged;
    ui::Signal<bool> windowActivated;  // WM_ACTIVATE
    ui::Signal<std::string> panelShown;  // ボトムパネルが表示中・切り替わった (起動の最初の描画より後)
    // ビルド先やキャッシュを消す前後に通知する。止めるのに時間がかかる機能は hold を終わるまで持つ
    ui::Signal<std::shared_ptr<void>> beforeCleanup;
    ui::Signal<> afterCleanup;

    // ---- テスト (CPP_EDITOR_TEST があるときだけ使われる) ----
    virtual void addTestState(const std::string& key, std::function<json::Value()> f) = 0;
    virtual void addTestOp(const std::string& op, std::function<json::Value(const json::Value&)> f) = 0;
};

}  // namespace app
