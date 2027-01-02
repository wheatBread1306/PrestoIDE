// ボトムの「Git」パネル: 左にコミットの履歴とグラフ、右に差分 (Scintilla)。境目はドラッグで動かせる
#pragma once
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "app/git_core.h"
#include "app/git_graph.h"
#include "ui/widget.h"

namespace app {

class GitHistoryPanel : public ui::Widget {
public:
    explicit GitHistoryPanel(HWND parent);
    ~GitHistoryPanel() override;

    enum class Mode { Loading, None, Ready };
    void setMode(Mode m);
    void setUncommittedCount(int count);
    void setCommits(std::vector<GitCommit> commits, bool hasMore);
    void appendCommits(std::vector<GitCommit> commits, bool hasMore);
    void setLoadingMore(bool loading);
    void setBusy(bool busy);

    void setDiff(const std::string& text);     // 出力を見せている間は、次に選ぶまで出さない
    void showOutput(const std::string& text);  // コミット失敗時の git 出力を差分の代わりに出す
    void clearOutput();
    const std::string& diff() const { return diff_; }
    const std::string& output() const { return output_; }

    void focusList();

    // テスト用
    int rowCount() const;
    int selectedRow() const;
    std::string selectedHash() const;
    int maxColumns() const;
    std::vector<std::string> topSubjects(int limit) const;
    bool selectRow(int row);
    bool selectByHashOrSubject(const std::string& key);

    std::function<void()> shown, loadMore;
    std::function<void(const std::string& hash)> commitSelected;
    std::function<void(bool focus)> uncommittedSelected;
    std::function<void(const std::string& name)> switchBranch;
    std::function<void(const std::string& remoteRef)> checkoutRemote;
    std::function<void(const std::string& hash)> createBranchAt;
    std::function<void(const std::string& hash)> checkoutCommit;
    std::function<void(const std::string& name)> deleteBranch;

protected:
    void paint(ui::Canvas& c) override;
    void layout() override;
    void mouse(const ui::MouseEvent& e) override;
    HCURSOR cursor(float x, float y) override;
    bool message(UINT m, WPARAM w, LPARAM l, LRESULT& result) override;

private:
    class LogList;
    void build();
    void showText();
    float splitX() const;
    ui::Rect splitterRect() const;

    std::unique_ptr<LogList> list_;
    HWND sci_ = nullptr;
    Mode mode_ = Mode::Loading;
    int uncommittedCount_ = 0;
    std::string diff_, output_, shownText_;
    float splitRatio_ = 0.52f;
    bool dragging_ = false;
    bool busy_ = false;
};

}  // namespace app
