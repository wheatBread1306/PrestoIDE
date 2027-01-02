// 左の「Git」パネル: 今のブランチ (押すと切り替え)、変更の一覧 (右クリックで 1 ファイルの変更を破棄)、未 push コミット一覧、メッセージ欄、直前のコミットを直す (amend) チェック、コミット・push・フェッチ・プルのボタン。差分と履歴は下の GitHistoryPanel が持つ
#pragma once
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "app/git_core.h"
#include "ui/controls.h"

namespace app {

// 一覧と状態に出す 1 文字: M A D R C T U ?
char gitMark(const GitEntry& e);
// その 1 文字の色。エクスプローラーでも同じ色を使う
ui::Color gitMarkColor(char mark);

struct GitPushState {
    std::string branch;
    std::string upstream;
    bool hasRemote = false;
    bool hasUpstream = false;
    bool upstreamGone = false;
    int unpushed = 0;
    int behind = 0;
    bool pushing = false;
    bool syncing = false;  // フェッチかプルが動いている
    bool blocked = false;  // コミット・ブランチの切り替え・GitHub への作成・変更の破棄が動いている
};

class GitPanel : public ui::Widget {
public:
    explicit GitPanel(HWND parent);
    ~GitPanel() override;

    enum class Mode { Loading, None, Ready };  // None は「Git のリポジトリではありません」
    void setMode(Mode m);
    // 選択とチェックはパスで引き継ぐ。新しいものはチェックつき
    void setEntries(std::vector<GitEntry> list);
    const std::vector<GitEntry>& entries() const { return entries_; }
    bool isChecked(const std::string& path) const { return !unchecked_.contains(path); }
    bool check(const std::string& path, bool on);  // 無ければ false
    bool select(const std::string& path);          // 無ければ false
    const GitEntry* selected() const;

    void setUnpushed(std::vector<GitCommit> commits, int total);
    bool selectUnpushed(const std::string& hashOrSubject);  // 無ければ false
    void setPushState(GitPushState state);

    std::string message() const;
    void setMessage(const std::string& text);
    void rejectMessage();                                    // 欄を赤くしてフォーカス
    void setNote(const std::string& text, ui::Color color);  // ボタンの下の 1 行
    bool amending() const { return amend_; }
    void setAmending(bool on);                               // 直前のコミットを直すモード (チェックボックスと同じ。通知は出さない)
    void setBusy(bool busy);                                 // コミット中。一覧とボタンを止める

    void focusList();
    void focusMessage();

    std::function<void()> shown, amendToggled, commit, push, fetch, pull, openHistory, openBranches, stashSave, openStashes;
    std::function<void(const GitEntry&)> selectionChanged, open, openDiff, discard;  // discard は右クリックの「変更を破棄」。確認は受け取った側が出す
    std::function<void(const std::string& hash)> unpushedSelected;

protected:
    void paint(ui::Canvas& c) override;
    void layout() override;
    void mouse(const ui::MouseEvent& e) override;
    void onTimer(UINT_PTR id) override;
    bool message(UINT m, WPARAM w, LPARAM l, LRESULT& result) override;

private:
    void build();
    void refreshRows();
    void refreshUnpushedRows();
    ui::Row row(int index) const;
    ui::Row unpushedRow(int index) const;
    void choose(int index);
    void chooseUnpushed(int index);
    void entryMenu(int index, POINT screen);
    bool canDiscard() const;
    bool canStash() const;
    bool isDetached() const;
    bool showPushButton() const;
    bool canPush() const;
    std::string pushLabel() const;
    SyncButtons syncButtons() const;
    std::string pullLabel() const;

    std::unique_ptr<ui::ListView> list_;          // ウィンドウの中身は、初めて見せるときに作る
    std::unique_ptr<ui::ListView> unpushedList_;  // push していないコミットの一覧
    std::unique_ptr<ui::TextBox> input_;
    Mode mode_ = Mode::Loading;
    std::vector<GitEntry> entries_;
    std::vector<GitCommit> unpushed_;
    int unpushedTotal_ = 0;
    GitPushState push_;
    std::set<std::string> unchecked_;
    std::string selected_, selectedUnpushed_, note_;
    ui::Color noteColor_;
    ui::Rect fetchButton_, pullButton_, stashButton_, historyButton_, branchButton_, unpushedHeader_, commitButton_, pushButton_, noteRect_, amendRect_;
    bool amend_ = false, hoverAmend_ = false, pressedAmend_ = false, busy_ = false, hoverCommit_ = false, pressedCommit_ = false;
    bool hoverPush_ = false, pressedPush_ = false;
    bool hoverFetch_ = false, pressedFetch_ = false, hoverPull_ = false, pressedPull_ = false;
    bool hoverStash_ = false, pressedStash_ = false;
    bool hoverHistory_ = false, pressedHistory_ = false;
    bool hoverBranch_ = false, pressedBranch_ = false;
};

}  // namespace app
