// Git の変更一覧・コミット・push・フェッチ・プル・1 ファイルの変更の破棄・ブランチの切り替えと作成・gh での GitHub リモート作成 (左 "git"、Alt+9、Ctrl+K) と、履歴グラフ・差分 (ボトム "git")。
// フェッチとプル (git pull --ff-only だけ。マージやリベースはしない) もここ。変更の破棄は 1 ファイルずつ、必ず確認を出す (リポジトリ全体の reset や clean はしない)。切り替えは強制しない (作業中の変更で失敗したら git の理由を見せるだけ)
#include <algorithm>
#include <ctime>
#include <map>
#include <memory>
#include <optional>
#include <utility>

#include "app/code_timer.h"
#include "app/features.h"
#include "app/git_client.h"
#include "app/git_history.h"
#include "app/git_panel.h"
#include "core/files.h"
#include "core/i18n.h"
#include "core/text.h"
#include "editor/diff_view.h"
#include "editor/file_text.h"
#include "editor/line_diff.h"
#include "editor/worker.h"

namespace app {

namespace fs = std::filesystem;
namespace theme = ui::theme;

namespace {

constexpr UINT kDelayMs = 500;
constexpr UINT kDiffDelayMs = 300;
constexpr int kLogPageSize = 500;

bool below(const fs::path& rel) { return !rel.empty() && *rel.begin() != L".." && !rel.is_absolute(); }

// .git の中で、状態が変わったと分かるものだけ。objects や *.lock は数が多いので見ない
bool gitFileMatters(const fs::path& inGitDir) {
    if (inGitDir.extension() == L".lock" || inGitDir.empty()) return false;
    const std::wstring first = inGitDir.begin()->wstring();
    return first == L"index" || first == L"HEAD" || first == L"ORIG_HEAD" || first == L"refs" || first == L"packed-refs" || first == L"config";
}

// 履歴に影響するもの (HEAD と refs)
bool gitRefsMatters(const fs::path& inGitDir) {
    if (inGitDir.extension() == L".lock" || inGitDir.empty()) return false;
    const std::wstring first = inGitDir.begin()->wstring();
    return first == L"HEAD" || first == L"ORIG_HEAD" || first == L"refs" || first == L"packed-refs";
}

bool matters(const fs::path& file, const fs::path& root) {
    const fs::path rel = file.lexically_relative(root);
    if (!below(rel)) return true;
    if (*rel.begin() == L".git") {
        const fs::path inside = rel.lexically_relative(L".git");
        return inside == L"." || gitFileMatters(inside);
    }
    return std::ranges::none_of(rel.parent_path(), [](const fs::path& part) { return ignoredDir(part.native()); });
}

class GitFeature : public Feature {
public:
    explicit GitFeature(Shell& shell)
        : shell_(shell),
          panel_(shell.leftParent()),
          history_(shell.panelParent()),
          timer_([this] { refresh(); }),
          first_([this] { begin(); }),
          git_(shell.root(), shell.post()) {
        panel_.shown = [this] {
            opened_ = true;
            refresh();
        };
        panel_.commit = [this] { commit(); };
        panel_.amendToggled = [this] { amendToggled(); };
        panel_.push = [this] { push(); };
        panel_.fetch = [this] { fetch(); };
        panel_.pull = [this] { pull(); };
        panel_.discard = [this](const GitEntry& e) { discard(e); };
        panel_.openHistory = [this] { openHistory(); };
        panel_.openBranches = [this] { openBranches(); };
        panel_.stashSave = [this] { stashSave(); };
        panel_.openStashes = [this] { openStashes(); };
        panel_.selectionChanged = [this](const GitEntry& e) {
            history_.clearOutput();
            shell_.showPanel("git", false);
            requestFileDiff(e);
        };
        panel_.unpushedSelected = [this](const std::string& hash) {
            history_.clearOutput();
            shell_.showPanel("git", false);
            requestCommitDiff(hash);
        };
        panel_.open = [this](const GitEntry& e) { openFile(e); };
        panel_.openDiff = [this](const GitEntry& e) { openDiffView(e); };

        LeftPanel lp;
        lp.id = "git";
        lp.title = core::tr("ソース管理");
        lp.icon = ui::Icon::Git;
        lp.hwnd = panel_.hwnd();
        lp.focus = [this] { panel_.focusList(); };
        shell_.addLeft(std::move(lp));

        history_.shown = [this] { onHistoryShown(); };
        history_.loadMore = [this] { loadMoreHistory(); };
        history_.commitSelected = [this](const std::string& hash) { requestCommitDiff(hash); };
        history_.uncommittedSelected = [this](bool focus) { shell_.showLeft("git", focus); };
        history_.switchBranch = [this](const std::string& name) { switchTo(name, false); };
        history_.checkoutRemote = [this](const std::string& remoteRef) { checkoutRemote(remoteRef); };
        history_.createBranchAt = [this](const std::string& hash) { createBranchAt(hash); };
        history_.checkoutCommit = [this](const std::string& hash) { checkoutCommit(hash); };
        history_.deleteBranch = [this](const std::string& name) { deleteBranch(name); };

        Panel p;
        p.id = "git";
        p.title = "Git";
        p.order = 70;
        p.hwnd = history_.hwnd();
        p.focus = [this] { history_.focusList(); };
        shell_.addPanel(std::move(p));

        const auto folder = [this] { return !shell_.root().empty(); };
        shell_.commands().add({"panel.git", core::tr("ソース管理"), {"Alt+9"}, [this] { toggle(); }, folder, true, Focus::Other, Group::Git});
        shell_.commands().add({"git.commit", core::tr("コミット"), {"Ctrl+K"}, [this] {
                                   shell_.showLeft("git", false);
                                   panel_.focusMessage();
                               }, folder, false, Focus::Other, Group::Git});
        shell_.commands().add({"git.amend", core::tr("直前のコミットを修正"), {}, [this] {
                                   shell_.showLeft("git", false);
                                   if (!panel_.amending()) {
                                       panel_.setAmending(true);
                                       amendToggled();
                                   }
                                   panel_.focusMessage();
                               }, [this] { return !shell_.root().empty() && repository_ && !busyWithGit(); }, false, Focus::Other, Group::Git});
        shell_.commands().add({"git.history", core::tr("グラフ"), {}, [this] { openHistory(); }, folder, false, Focus::Other, Group::Git});
        shell_.commands().add({"git.branch", core::tr("ブランチの切り替え…"), {}, [this] { openBranches(); },
                               [this] { return !shell_.root().empty() && !busyWithGit(); }, false, Focus::Other, Group::Git});
        shell_.commands().add({"git.deleteBranch", core::tr("ブランチを削除…"), {}, [this] { openDeleteBranches(); },
                               [this] { return !shell_.root().empty() && repository_ && !busyWithGit(); }, false, Focus::Other, Group::Git});
        shell_.commands().add({"git.createRemote", core::tr("GitHub にリポジトリを作成…"), {}, [this] { createRemote(); },
                               [this] { return !shell_.root().empty() && !busyWithGit(); }, false, Focus::Other, Group::Git});
        shell_.commands().add({"git.fetch", core::tr("フェッチ"), {}, [this] { fetch(); },
                               [this] { return !shell_.root().empty() && !pushing_ && !syncing_ && !busyWithGit(); }, false, Focus::Other, Group::Git});
        shell_.commands().add({"git.pull", core::tr("プル"), {}, [this] { pull(); },
                               [this] { return !shell_.root().empty() && !pushing_ && !syncing_ && !busyWithGit(); }, false, Focus::Other, Group::Git});
        shell_.commands().add({"git.openDiff", core::tr("選んだファイルの差分をエディタで開く"), {}, [this] {
                                   if (const GitEntry* e = panel_.selected()) openDiffView(*e);
                                   else refuse(core::tr("差分を見るファイルを一覧から選んでください"));
                               }, [this] { return !shell_.root().empty() && repository_; }, false, Focus::Other, Group::Git});
        shell_.commands().add({"git.discard", core::tr("選んだファイルの変更を破棄…"), {}, [this] { discardSelected(); },
                               [this] { return !shell_.root().empty() && repository_ && !busyWithGit(); }, false, Focus::Other, Group::Git});
        shell_.commands().add({"git.stash", core::tr("変更を退避…"), {}, [this] { stashSave(); },
                               [this] { return !shell_.root().empty() && repository_ && !busyWithGit(); }, false, Focus::Other, Group::Git});
        shell_.commands().add({"git.stashApply", core::tr("退避した変更を戻す…"), {}, [this] { openStashes(); },
                               [this] { return !shell_.root().empty() && repository_ && !busyWithGit(); }, false, Focus::Other, Group::Git});
        shell_.commands().add({"git.push", core::tr("プッシュ"), {}, [this] { push(); }, [this] { return !shell_.root().empty() && !pushing_ && !syncing_ && !discarding_ && !committing_ && !switching_ && !creatingRemote_ && !stashing_; }, false, Focus::Other, Group::Git});

        shell_.panelShown.connect([this](const std::string& id) {
            if (id == "git") onHistoryShown();
        });
        shell_.editor().opened.connect([this](editor::Document* d) { loadHead(d); });
        shell_.editor().closing.connect([this](editor::Document* d) { docDiffs_.erase(d); });
        shell_.editor().changed.connect([this](editor::Document* d) { scheduleDiff(d); });
        shell_.editor().saved.connect([this](editor::Document*) { request(); });
        shell_.filesChanged.connect([this](std::vector<fs::path> paths) {
            if (paths.empty() || std::ranges::any_of(paths, [this](const fs::path& f) { return matters(f, shell_.root()); })) request();
            if (paths.empty() || std::ranges::any_of(paths, [this](const fs::path& f) { return gitHeadChanged(f); })) reloadAllHeads();
            if (paths.empty() || std::ranges::any_of(paths, [this](const fs::path& f) { return gitRefsChanged(f); })) invalidateHistory();
        });
        shell_.windowActivated.connect([this](bool active) {
            if (active) request();
        });
        shell_.projectOpened.connect([this] { begin(); });
        shell_.trustGranted.connect([this] {
            begin();
            for (editor::Document* d : shell_.editor().documents()) loadHead(d);  // 確認の前に開いた文書
        });
        if (!shell_.root().empty()) first_.start(1000);  // CMake も C++ もないフォルダでは projectOpened が来ない

        shell_.addTestState("git", [this] { return testState(); });
        shell_.addTestOp("git", [this](const json::Value& v) { return testOp(v); });
    }

    ~GitFeature() override {
        for (auto& [tabId, _] : diffTabs_) shell_.removeTab(tabId);
        diffTabs_.clear();
    }

    bool canQuit() override {
        if (!committing_) return true;
        return ui::confirm(shell_.hwnd(), core::tr("コミット中です"), core::tr("フックの実行などで時間がかかっています。中断すると、コミットされないことがあります。"),
                           {core::tr("待つ"), core::tr("中断して終わる")}) == 1;
    }

private:
    // ---- 更新 ----

    void begin() {
        first_.stop();
        if (!shell_.trusted()) return;  // .git/config の設定でプログラムが動きうる
        if (std::exchange(started_, true)) return;
        refresh();
    }

    // 続けて来た知らせを 500ms まとめる。動いている間は、終わってからもう 1 回だけ
    void request() {
        if (!started_ || shell_.root().empty()) return;
        if (running_) again_ = true;
        else if (!timer_.waiting()) timer_.start(kDelayMs);
    }

    void refresh() {
        if (!started_ || shell_.root().empty()) return;
        timer_.stop();
        if (running_) {
            again_ = true;
            return;
        }
        running_ = true;
        const project::Project* p = shell_.project();
        git_.status(true, p ? p->environment() : core::currentEnvironment(), [this](GitSnapshot s) {
            running_ = false;
            apply(s);
            if (std::exchange(again_, false)) request();
        });
    }

    void apply(const GitSnapshot& s) {
        const bool wasRepo = repository_;
        repository_ = s.repository;
        if (!s.repository) {
            branch_.clear();
            upstream_.clear();
            hasRemote_ = hasUpstream_ = upstreamGone_ = false;
            unpushed_.clear();
            unpushedTotal_ = behind_ = 0;
            shell_.setStatus(StatusSlot::Git, "");
            shell_.setLeftBadge("git", "");
            shell_.setGitMarks({}, {});
            panel_.setEntries({});
            panel_.setUnpushed({}, 0);
            panel_.setMode(GitPanel::Mode::None);
            updatePushState();
            history_.setMode(GitHistoryPanel::Mode::None);
            history_.setUncommittedCount(0);
            history_.setCommits({}, false);
            historyDirty_ = true;
            historyLoaded_ = 0;
            historyHasMore_ = false;
            docDiffs_.clear();
            for (editor::Document* d : shell_.editor().documents()) shell_.editor().setChanges(d, {});
            return;
        }
        if (!s.error.empty()) {  // 一覧は前のまま残す
            panel_.setNote(core::trf("状態を読めません: {}", oneLine(s.error)), theme::error);
            noteIsStatus_ = true;
            return;
        }
        if (std::exchange(noteIsStatus_, false)) panel_.setNote("", theme::textDim);
        root_ = s.root;
        watch(s.gitDir);
        const bool branchChanged = branch_ != s.status.branch;
        branch_ = s.status.branch;
        if (!wasRepo || branchChanged) {
            reloadAllHeads();
            invalidateHistory();
        } else {
            for (editor::Document* d : shell_.editor().documents())
                if (!docDiffs_.contains(d)) loadHead(d);
        }
        std::string text = "⎇ " + branch_;
        if (s.full) ahead_ = (s.status.ahead ? " ↑" + std::to_string(s.status.ahead) : "") + (s.status.behind ? " ↓" + std::to_string(s.status.behind) : "");
        shell_.setStatus(StatusSlot::Git, text + ahead_);
        if (s.full) {
            upstream_ = s.status.upstream;
            hasRemote_ = s.hasRemote;
            hasUpstream_ = s.hasUpstream;
            upstreamGone_ = s.upstreamGone;
            unpushed_ = s.unpushed;
            unpushedTotal_ = s.unpushedTotal;
            behind_ = s.status.behind;
            panel_.setMode(GitPanel::Mode::Ready);
            panel_.setEntries(s.status.entries);
            shell_.setGitMarks(s.root, s.status.entries);
            panel_.setUnpushed(s.unpushed, s.unpushedTotal);
            const std::string badge = s.status.entries.empty() ? "" : std::to_string(s.status.entries.size());
            shell_.setLeftBadge("git", badge);
            history_.setUncommittedCount(static_cast<int>(s.status.entries.size()));
            if (!showingCommit_ && shell_.activePanel() == "git") {
                if (const GitEntry* e = panel_.selected()) requestFileDiff(*e);
                else history_.setDiff("");
            }
        }
        updatePushState();
        if (historyOpened_ && historyDirty_ && shell_.activePanel() == "git") reloadHistory();
    }

    // 開いたフォルダがリポジトリの途中や worktree だと、.git は shell の監視の外にある
    void watch(const fs::path& gitDir) {
        if (gitDir == watched_) return;
        watched_ = gitDir;
        watcher_.reset();
        if (below(gitDir.lexically_relative(shell_.root()))) return;
        watcher_ = std::make_unique<core::DirWatcher>(gitDir, shell_.post(), [this, gitDir](std::vector<fs::path> paths) {
            if (paths.empty() || std::ranges::any_of(paths, [&](const fs::path& f) { return gitFileMatters(f.lexically_relative(gitDir)); })) {
                request();
                reloadAllHeads();
            }
            if (paths.empty() || std::ranges::any_of(paths, [&](const fs::path& f) { return gitRefsMatters(f.lexically_relative(gitDir)); })) {
                invalidateHistory();
            }
        });
    }

    // ---- 履歴 ----

    void onHistoryShown() {
        historyOpened_ = true;
        const bool wasOpened = std::exchange(opened_, true);
        if (!wasOpened && started_) refresh();
        if (repository_ && historyDirty_) reloadHistory();
    }

    void invalidateHistory() {
        historyDirty_ = true;
        if (repository_ && shell_.activePanel() == "git") reloadHistory();
    }

    void reloadHistory() {
        if (!repository_ || shell_.root().empty()) return;
        if (historyLoading_) {
            historyReloadQueued_ = true;
            return;
        }
        historyDirty_ = false;
        historyLoading_ = true;
        const int gen = ++logGen_;
        const int count = std::clamp(historyLoaded_, kLogPageSize, 2000);
        const project::Project* p = shell_.project();
        git_.log(0, count, p ? p->environment() : core::currentEnvironment(), [this, gen](GitLogPage page) {
            historyLoading_ = false;
            if (gen == logGen_ && repository_) {
                history_.setMode(GitHistoryPanel::Mode::Ready);
                if (page.ok) {
                    historyLoaded_ = static_cast<int>(page.commits.size());
                    historyHasMore_ = page.hasMore;
                    history_.setCommits(std::move(page.commits), page.hasMore);
                } else if (!page.error.empty()) {
                    history_.showOutput(page.error);
                }
            }
            if (std::exchange(historyReloadQueued_, false) && historyDirty_ && shell_.activePanel() == "git") reloadHistory();
        });
    }

    void loadMoreHistory() {
        if (!repository_ || historyLoading_ || !historyHasMore_ || shell_.root().empty()) return;
        historyLoading_ = true;
        const int gen = logGen_;
        const int skip = historyLoaded_;
        const project::Project* p = shell_.project();
        git_.log(skip, kLogPageSize, p ? p->environment() : core::currentEnvironment(), [this, gen](GitLogPage page) {
            historyLoading_ = false;
            if (gen == logGen_ && repository_ && page.ok) {
                historyLoaded_ += static_cast<int>(page.commits.size());
                historyHasMore_ = page.hasMore;
                history_.appendCommits(std::move(page.commits), page.hasMore);
            } else {
                history_.setLoadingMore(false);
            }
            if (std::exchange(historyReloadQueued_, false) && historyDirty_ && shell_.activePanel() == "git") reloadHistory();
        });
    }

    // ---- 編集中の行差分 (HEAD との比較) ----

    bool gitHeadChanged(const fs::path& file) const {
        const fs::path rel = file.lexically_relative(shell_.root());
        if (!below(rel) || *rel.begin() != L".git") return false;
        const fs::path inside = rel.lexically_relative(L".git");
        return inside == L"." || gitFileMatters(inside);
    }

    bool gitRefsChanged(const fs::path& file) const {
        const fs::path rel = file.lexically_relative(shell_.root());
        if (!below(rel) || *rel.begin() != L".git") return false;
        const fs::path inside = rel.lexically_relative(L".git");
        return inside == L"." || gitRefsMatters(inside);
    }

    void loadHead(editor::Document* d) {
        if (!d || shell_.root().empty() || !shell_.trusted()) return;
        docDiffs_[d];
        const project::Project* p = shell_.project();
        git_.showHead(d->path(), p ? p->environment() : core::currentEnvironment(), [this, d](GitHeadContent h) {
            const auto it = docDiffs_.find(d);
            if (it == docDiffs_.end()) return;
            if (!h.tracked) {
                it->second.head.reset();
                shell_.editor().setChanges(d, {});
                return;
            }
            it->second.head = std::move(h.text);
            runDiff(d);
        });
    }

    void reloadAllHeads() {
        for (editor::Document* d : shell_.editor().documents()) loadHead(d);
    }

    void scheduleDiff(editor::Document* d) {
        const auto it = docDiffs_.find(d);
        if (it == docDiffs_.end() || !it->second.head) return;
        if (!it->second.timer) it->second.timer = std::make_unique<Timer>([this, d] { runDiff(d); });
        it->second.timer->start(kDiffDelayMs);
    }

    void runDiff(editor::Document* d) {
        const auto it = docDiffs_.find(d);
        if (it == docDiffs_.end() || !it->second.head) return;
        const int version = d->version();
        std::string head = *it->second.head;
        std::string current = d->text();
        diffWorker_.add([this, d, version, head = std::move(head), current = std::move(current), post = shell_.post(),
                         alive = std::weak_ptr<bool>(diffAlive_)] {
            auto changes = editor::diffLines(head, current);
            post([this, d, version, changes = std::move(changes), alive]() mutable {
                if (alive.expired() || !docDiffs_.contains(d)) return;
                if (d->version() != version) return;
                shell_.editor().setChanges(d, std::move(changes));
            });
        });
    }

    void requestFileDiff(const GitEntry& e) {
        showingCommit_ = false;
        diffTarget_ = e.path;
        git_.diff(e, [this, path = e.path](std::string text) {
            if (!showingCommit_ && diffTarget_ == path) history_.setDiff(text);
        });
    }

    void requestCommitDiff(const std::string& hash) {
        showingCommit_ = true;
        diffTarget_ = hash;
        history_.setDiff("");
        git_.showCommit(hash, [this, hash](std::string text) {
            if (showingCommit_ && diffTarget_ == hash) history_.setDiff(text);
        });
    }

    // ---- 操作 ----

    void toggle() {
        if (panel_.focused() && shell_.activeLeft() == "git") return shell_.hideLeft();
        if (shell_.activeLeft() == "git") refresh();  // 見せたときは shown から始まる
        shell_.showLeft("git", true);
    }

    void openHistory() { shell_.showPanel("git", true); }

    void openFile(const GitEntry& e) {
        if (e.path.ends_with('/')) return;
        if (e.work == 'D' || e.index == 'D') return panel_.setNote(core::tr("削除されたファイルです"), theme::textDim);
        shell_.editor().open(root_ / core::pathFromUtf8(e.path));
    }

    void openDiffView(const GitEntry& e) {
        if (!repository_ || e.path.ends_with('/')) return;
        const fs::path fullPath = root_ / core::pathFromUtf8(e.path);
        const bool deleted = e.work == 'D' || (e.index == 'D' && e.work == '.');
        std::string rightText;
        if (!deleted) {
            if (const editor::Document* d = shell_.editor().find(fullPath)) {
                rightText = d->text();
            } else {
                const auto bytes = core::readFile(fullPath);
                if (!bytes) return refuse(core::tr("バイナリファイルまたは読めないファイルのため差分を表示できません"));
                const auto decoded = editor::decodeFile(*bytes);
                if (!decoded) return refuse(core::tr("バイナリファイルまたは読めないファイルのため差分を表示できません"));
                rightText = std::move(decoded->text);
            }
        }
        if (e.index == '?') {
            showDiffTab(e, fullPath, deleted, {}, std::move(rightText));
            return;
        }
        const fs::path headPath = e.oldPath.empty() ? fullPath : (root_ / core::pathFromUtf8(e.oldPath));
        const project::Project* p = shell_.project();
        git_.showHead(headPath, p ? p->environment() : core::currentEnvironment(),
                      [this, e, fullPath, deleted, rightText = std::move(rightText)](GitHeadContent h) mutable {
                          showDiffTab(e, fullPath, deleted, h.tracked ? std::move(h.text) : std::string(), std::move(rightText));
                      });
    }

    void showDiffTab(const GitEntry& e, const fs::path& fullPath, bool deleted, std::string leftText, std::string rightText) {
        const std::string tabId = "git.diff:" + e.path;
        editor::DiffOptions opt;
        opt.leftTitle = e.index == '?' ? core::tr("新規ファイル") : ("HEAD — " + (e.oldPath.empty() ? e.path : e.oldPath));
        opt.rightTitle = deleted ? core::tr("削除") : (std::string(core::tr("作業ツリー")) + " — " + e.path);
        opt.leftText = std::move(leftText);
        opt.rightText = std::move(rightText);
        opt.filePath = fullPath;
        opt.editableRight = false;
        opt.showDecisionButtons = false;

        if (auto it = diffTabs_.find(tabId); it != diffTabs_.end()) {
            it->second->setTexts(std::move(opt.leftText), std::move(opt.rightText));
            shell_.showTab(tabId, true);
            return;
        }
        auto view = editor::DiffView::create(shell_.sideParent(), shell_.post(), std::move(opt));
        if (!view) return refuse(core::tr("差分の画面を作れませんでした"));
        editor::DiffView* rawPtr = view.get();
        diffTabs_[tabId] = std::move(view);
        const std::string title = core::pathUtf8(fullPath.filename()) + " (差分)";
        shell_.addDocumentTab(tabId, title, ui::Icon::Git, rawPtr, [this, tabId] { closeDiffTab(tabId); });
        shell_.showTab(tabId, true);
    }

    void closeDiffTab(const std::string& tabId) {
        shell_.removeTab(tabId);
        auto it = diffTabs_.find(tabId);
        if (it == diffTabs_.end()) return;
        std::unique_ptr<editor::DiffView> view = std::move(it->second);
        diffTabs_.erase(it);
        shell_.post()([v = std::shared_ptr<editor::DiffView>(std::move(view))] {});
    }

    void commit() {
        if (committing_ || !repository_) return;
        if (syncing_) return refuse(core::tr("フェッチ・プルが終わってからコミットしてください"));
        if (discarding_) return refuse(core::tr("変更の破棄が終わってからコミットしてください"));
        if (switching_) return refuse(core::tr("ブランチの切り替えが終わってからコミットしてください"));
        if (creatingRemote_) return refuse(core::tr("GitHub への作成が終わってからコミットしてください"));
        if (stashing_) return refuse(core::tr("変更の退避が終わってからコミットしてください"));
        shell_.editor().clearNotice("git");
        std::vector<std::string> paths;
        for (const GitEntry& e : panel_.entries()) {
            if (e.conflicted) return refuse(core::tr("先にターミナルで衝突を解決してください"));
            if (panel_.isChecked(e.path)) paths.push_back(e.path);
        }
        const bool amend = panel_.amending();
        if (paths.empty() && !amend) return refuse(core::tr("コミットするファイルを選んでください"));
        const std::string message = panel_.message();
        if (message.find_first_not_of(" \t\r\n") == std::string::npos) {
            refuse(core::tr("メッセージを書いてください"));
            return panel_.rejectMessage();
        }
        if (!shell_.editor().saveAll()) return refuse(core::tr("保存できないファイルがあります"));
        committing_ = true;
        updatePushState();
        shell_.refreshCommands();
        panel_.setBusy(true);
        panel_.setNote("", theme::textDim);
        auto done = [this, message, amend](const GitCommitResult& r) {
            committing_ = false;
            updatePushState();
            shell_.refreshCommands();
            panel_.setBusy(false);
            if (r.ok) {
                if (panel_.message() == message) panel_.setMessage("");  // 待つ間に次を書き始めていたら残す
                if (amend) {
                    panel_.setAmending(false);
                    amendLoaded_.clear();
                    amendDraft_.clear();
                }
                history_.showOutput("");
                panel_.setNote(amend ? core::tr("コミットを修正しました") : core::tr("コミットしました"), theme::ok);
                reloadAllHeads();
                invalidateHistory();
            } else {
                const std::string what = amend ? core::tr("コミットを修正できませんでした") : core::tr("コミットできませんでした");
                panel_.setNote(what, theme::error);
                history_.showOutput(r.output);
                shell_.showPanel("git", false);
                shell_.editor().showNotice({"git", what + ": " + oneLine(r.output), theme::error,
                                            {{core::tr("くわしく"), [this] { shell_.showPanel("git", true); }}}, nullptr});
            }
            refresh();
        };
        if (!amend) return git_.commit(std::move(paths), message, std::move(done));
        // 修正の前に、直前のコミットを今の状態で読み直す。push 済みなら、確認なしには進めない
        git_.amendInfo([this, paths = std::move(paths), message, done = std::move(done)](GitAmendInfo info) mutable {
            const auto stop = [this](const std::string& why, bool error = true) {
                committing_ = false;
                updatePushState();
                shell_.refreshCommands();
                panel_.setBusy(false);
                panel_.setNote(why, error ? theme::error : theme::textDim);
            };
            if (!info.ok) return stop(core::trf("直前のコミットを読めません: {}", oneLine(info.error)));
            switch (planAmend(info.inputs)) {
            case AmendDecision::NoCommit: return stop(core::tr("修正するコミットがありません"));
            case AmendDecision::Merge: return stop(core::tr("マージコミットは修正できません。ターミナルで操作してください"));
            case AmendDecision::Pushed:
                if (ui::confirm(shell_.hwnd(), core::tr("プッシュ済みのコミットを修正しますか?"),
                                core::tr("直前のコミットは、すでにリモートにプッシュされています。修正するとコミットが置き換わり、"
                                         "次にプッシュするには force push が必要です (このエディターは force push をしません)。"
                                         "ほかの人がこのコミットを取得していると、履歴が食い違います。"),
                                {core::tr("キャンセル"), core::tr("修正する")}) != 1)
                    return stop("", false);
                break;
            case AmendDecision::Ok: break;
            }
            git_.amend(std::move(paths), message, std::move(done));
        });
    }

    // ---- 直前のコミットの修正 (amend) ----

    // チェックが切り替わった (パネルの表示は済み)。入れたときは直前のメッセージを欄に出し、書きかけは戻せるよう取っておく
    void amendToggled() {
        if (!panel_.amending()) {
            if (panel_.message() == amendLoaded_) panel_.setMessage(amendDraft_);  // 直前のメッセージのままなら、書きかけに戻す
            amendLoaded_.clear();
            amendDraft_.clear();
            if (!committing_) panel_.setNote("", theme::textDim);
            return;
        }
        if (busyWithGit() || !repository_) {
            panel_.setAmending(false);
            return refuse(core::tr("ほかの Git の操作が終わってから修正してください"));
        }
        amendDraft_ = panel_.message();
        git_.amendInfo([this](GitAmendInfo info) {
            if (!panel_.amending()) return;  // 待つ間に切られた
            if (!info.ok) {
                panel_.setAmending(false);
                return refuse(core::trf("直前のコミットを読めません: {}", oneLine(info.error)));
            }
            switch (planAmend(info.inputs)) {
            case AmendDecision::NoCommit:
                panel_.setAmending(false);
                return refuse(core::tr("まだコミットがないため、修正できません"));
            case AmendDecision::Merge:
                panel_.setAmending(false);
                return refuse(core::tr("マージコミットは修正できません。ターミナルで操作してください"));
            case AmendDecision::Pushed:
                panel_.setNote(core::tr("プッシュ済みのコミットです。修正すると force push が必要になります"), theme::warning);
                break;
            case AmendDecision::Ok: panel_.setNote("", theme::textDim); break;
            }
            amendLoaded_ = info.message;
            panel_.setMessage(info.message);
        });
    }

    // ---- ブランチ ----

    bool busyWithGit() const { return committing_ || pushing_ || syncing_ || discarding_ || switching_ || creatingRemote_ || stashing_; }

    void openBranches() {
        if (!repository_ || shell_.root().empty()) return;
        if (busyWithGit()) return refuse(core::tr("ほかの Git の操作が終わってから切り替えてください"));
        const project::Project* p = shell_.project();
        git_.branches(p ? p->environment() : core::currentEnvironment(), [this](GitBranchList list) {
            if (!list.ok) return refuse(core::trf("ブランチの一覧を読めません: {}", oneLine(list.error)));
            if (busyWithGit()) return;
            std::vector<ui::PickItem> items;
            items.push_back({core::tr("新しいブランチを作成…"), core::tr("今の HEAD から作って切り替える"), "", ui::Icon::Git});
            items.push_back({core::tr("ブランチを削除…"), core::tr("ローカルのブランチを削除する"), "", ui::Icon::Git});
            for (const GitBranch& b : list.branches) {
                ui::PickItem item;
                item.text = b.name;
                item.detail = b.current ? core::tr("現在のブランチ") : b.upstream;
                item.icon = ui::Icon::Git;
                items.push_back(std::move(item));
            }
            const int current = static_cast<int>(std::ranges::find(list.branches, true, &GitBranch::current) - list.branches.begin());
            ui::PickOptions options;
            options.placeholder = core::tr("切り替えるブランチ");
            options.selected = current < static_cast<int>(list.branches.size()) ? current + 2 : 0;
            ui::pick(shell_.hwnd(), std::move(items), std::move(options), [this, branches = std::move(list.branches)](int index) {
                if (index == 0) return createBranch();
                if (index == 1) return openDeleteBranches();
                if (index < 2 || index > static_cast<int>(branches.size()) + 1) return;
                const GitBranch& b = branches[static_cast<size_t>(index - 2)];
                if (!b.current) switchTo(b.name, false);
            });
        });
    }

    void createBranch() {
        const auto name = ui::prompt(shell_.hwnd(), core::tr("新しいブランチの名前 (今の HEAD から作ります)"), "");
        if (!name) return;
        if (!isValidBranchName(*name)) return refuse(core::trf("ブランチ名に使えない文字や形式です: {}", *name));
        switchTo(*name, true);
    }

    void createBranchAt(const std::string& hash) {
        if (!repository_ || busyWithGit()) return;
        const std::string shortHash = hash.size() > 7 ? hash.substr(0, 7) : hash;
        const auto name = ui::prompt(shell_.hwnd(), core::trf("新しいブランチの名前 ({} から作ります)", shortHash), "");
        if (!name) return;
        if (!isValidBranchName(*name)) return refuse(core::trf("ブランチ名に使えない文字や形式です: {}", *name));
        switchTo(*name, true, hash);
    }

    void checkoutRemote(const std::string& remoteRef) {
        if (!repository_ || busyWithGit()) return;
        const std::string localName = remoteBranchLocalName(remoteRef);
        if (localName.empty()) return refuse(core::trf("リモートブランチ名を解決できません: {}", remoteRef));
        shell_.editor().clearNotice("git");
        switching_ = true;
        updatePushState();
        shell_.refreshCommands();
        panel_.setNote(core::trf("{} に切り替えています…", localName), theme::textDim);
        git_.checkoutRemoteBranch(remoteRef, localName, [this, localName](const GitSwitchResult& r) {
            switching_ = false;
            updatePushState();
            shell_.refreshCommands();
            if (r.ok) {
                history_.showOutput("");
                panel_.setNote(core::trf("ブランチ {} に切り替えました", localName), theme::ok);
                shell_.editor().checkDisk({});
                reloadAllHeads();
                invalidateHistory();
            } else {
                panel_.setNote(core::tr("切り替えできませんでした"), theme::error);
                history_.showOutput(r.output);
                shell_.showPanel("git", false);
                shell_.editor().showNotice({"git", core::trf("切り替えできませんでした: {}", oneLine(r.output)), theme::error,
                                            {{core::tr("くわしく"), [this] { shell_.showPanel("git", true); }}}, nullptr});
            }
            refresh();
        });
    }

    void checkoutCommit(const std::string& hash) {
        if (!repository_ || busyWithGit()) return;
        const std::string shortHash = hash.size() > 7 ? hash.substr(0, 7) : hash;
        if (ui::confirm(shell_.hwnd(), core::trf("コミット {} をチェックアウトしますか?", shortHash),
                        core::tr("ブランチから切り離された状態 (detached HEAD) になります。新しいコミットを作る前にブランチを作成してください。"),
                        {core::tr("キャンセル"), core::tr("チェックアウトする")}) != 1)
            return;
        if (!repository_ || busyWithGit()) return;
        shell_.editor().clearNotice("git");
        switching_ = true;
        updatePushState();
        shell_.refreshCommands();
        panel_.setNote(core::trf("{} に切り替えています…", shortHash), theme::textDim);
        git_.checkoutCommit(hash, [this, shortHash](const GitSwitchResult& r) {
            switching_ = false;
            updatePushState();
            shell_.refreshCommands();
            if (r.ok) {
                history_.showOutput("");
                panel_.setNote(core::trf("コミット {} に切り替えました (detached HEAD)", shortHash), theme::ok);
                shell_.editor().checkDisk({});
                reloadAllHeads();
                invalidateHistory();
            } else {
                panel_.setNote(core::tr("切り替えできませんでした"), theme::error);
                history_.showOutput(r.output);
                shell_.showPanel("git", false);
                shell_.editor().showNotice({"git", core::trf("切り替えできませんでした: {}", oneLine(r.output)), theme::error,
                                            {{core::tr("くわしく"), [this] { shell_.showPanel("git", true); }}}, nullptr});
            }
            refresh();
        });
    }

    void openDeleteBranches() {
        if (!repository_ || shell_.root().empty()) return;
        if (busyWithGit()) return refuse(core::tr("ほかの Git の操作が終わってから削除してください"));
        const project::Project* p = shell_.project();
        git_.branches(p ? p->environment() : core::currentEnvironment(), [this](GitBranchList list) {
            if (!list.ok) return refuse(core::trf("ブランチの一覧を読めません: {}", oneLine(list.error)));
            if (busyWithGit()) return;
            std::vector<GitBranch> deletable;
            std::vector<ui::PickItem> items;
            for (const GitBranch& b : list.branches) {
                if (b.current) continue;
                ui::PickItem item;
                item.text = b.name;
                item.detail = b.upstream;
                item.icon = ui::Icon::Git;
                items.push_back(std::move(item));
                deletable.push_back(b);
            }
            if (deletable.empty()) return refuse(core::tr("削除できるブランチがありません"));
            ui::PickOptions options;
            options.placeholder = core::tr("削除するブランチ");
            ui::pick(shell_.hwnd(), std::move(items), std::move(options), [this, deletable = std::move(deletable)](int index) {
                if (index < 0 || index >= static_cast<int>(deletable.size())) return;
                deleteBranch(deletable[static_cast<size_t>(index)].name);
            });
        });
    }

    void deleteBranch(const std::string& name) {
        if (!repository_ || busyWithGit()) return;
        if (name == branch_) return refuse(core::tr("現在のブランチは削除できません"));
        if (ui::confirm(shell_.hwnd(), core::trf("ブランチ {} を削除しますか?", name),
                        core::tr("マージされていない変更がある場合は削除できません (あとで強制削除を確認できます)。"),
                        {core::tr("キャンセル"), core::tr("削除する")}) != 1)
            return;
        if (!repository_ || busyWithGit()) return;
        runDeleteBranch(name, false);
    }

    void runDeleteBranch(const std::string& name, bool force) {
        shell_.editor().clearNotice("git");
        switching_ = true;
        updatePushState();
        shell_.refreshCommands();
        panel_.setNote(core::trf("ブランチ {} を削除しています…", name), theme::textDim);
        git_.deleteBranch(name, force, [this, name, force](const GitDeleteBranchResult& r) {
            switching_ = false;
            updatePushState();
            shell_.refreshCommands();
            if (r.ok) {
                history_.showOutput("");
                panel_.setNote(core::trf("ブランチ {} を削除しました", name), theme::ok);
                invalidateHistory();
                refresh();
            } else if (r.notMerged && !force) {
                if (ui::confirm(shell_.hwnd(), core::trf("ブランチ {} を強制削除しますか?", name),
                                core::tr("マージされていない変更があるため削除できませんでした。強制削除 (`git branch -D`) しますか?"),
                                {core::tr("キャンセル"), core::tr("強制削除する")}) == 1) {
                    if (!repository_ || busyWithGit()) return;
                    runDeleteBranch(name, true);
                } else {
                    refresh();
                }
            } else {
                panel_.setNote(core::tr("ブランチを削除できませんでした"), theme::error);
                history_.showOutput(r.output);
                shell_.showPanel("git", false);
                shell_.editor().showNotice({"git", core::trf("ブランチを削除できませんでした: {}", oneLine(r.output)), theme::error,
                                            {{core::tr("くわしく"), [this] { shell_.showPanel("git", true); }}}, nullptr});
                refresh();
            }
        });
    }

    // 保存していない編集はそのまま。切り替えで書き換わったファイルは、外での変更として取り込む
    void switchTo(const std::string& name, bool create, const std::string& startPoint = {}) {
        if (!repository_ || busyWithGit()) return;
        shell_.editor().clearNotice("git");
        switching_ = true;
        updatePushState();
        shell_.refreshCommands();
        panel_.setNote(core::trf("{} に切り替えています…", name), theme::textDim);
        git_.switchBranch(name, create, [this, name, create](const GitSwitchResult& r) {
            switching_ = false;
            updatePushState();
            shell_.refreshCommands();
            if (r.ok) {
                history_.showOutput("");
                panel_.setNote(create ? core::trf("ブランチ {} を作って切り替えました", name) : core::trf("ブランチ {} に切り替えました", name), theme::ok);
                shell_.editor().checkDisk({});
                reloadAllHeads();
                invalidateHistory();
            } else {
                panel_.setNote(core::tr("切り替えできませんでした"), theme::error);
                history_.showOutput(r.output);
                shell_.showPanel("git", false);
                shell_.editor().showNotice({"git", core::trf("切り替えできませんでした: {}", oneLine(r.output)), theme::error,
                                            {{core::tr("くわしく"), [this] { shell_.showPanel("git", true); }}}, nullptr});
            }
            refresh();
        }, startPoint);
    }

    // ---- 変更の退避 (stash) ----

    // 結果を知らせて、画面を読み直す。ファイルが書き換わるので、開いているエディターにも伝える
    void stashDone(const GitStashResult& r, const std::string& okNote, const std::string& failNote, bool kept) {
        stashing_ = false;
        updatePushState();
        shell_.refreshCommands();
        if (r.ok) {
            history_.showOutput("");
            panel_.setNote(r.nothing ? core::tr("退避する変更がありません") : okNote, r.nothing ? theme::textDim : theme::ok);
            shell_.editor().checkDisk({});
            reloadAllHeads();
            invalidateHistory();
        } else {
            panel_.setNote(failNote, theme::error);
            history_.showOutput(r.output);
            shell_.showPanel("git", false);
            shell_.editor().showNotice({"git", failNote + ": " + oneLine(r.output) + (kept ? std::string(" ") + core::tr("(退避は残してあります)") : std::string()),
                                        theme::error, {{core::tr("くわしく"), [this] { shell_.showPanel("git", true); }}}, nullptr});
            shell_.editor().checkDisk({});  // 衝突で一部だけ書き換わっていることがある
        }
        refresh();
    }

    void stashSave() {
        if (!repository_ || shell_.root().empty()) return;
        if (busyWithGit()) return refuse(core::tr("ほかの Git の操作が終わってから退避してください"));
        const auto message = ui::prompt(shell_.hwnd(), core::tr("退避のメッセージ (空でもかまいません。未追跡のファイルも退避します)"), "");
        if (!message) return;
        stashSave(*message);
    }

    void stashSave(const std::string& message) {
        if (!repository_ || busyWithGit()) return;
        shell_.editor().clearNotice("git");
        stashing_ = true;
        updatePushState();
        shell_.refreshCommands();
        panel_.setNote(core::tr("変更を退避しています…"), theme::textDim);
        git_.stash(message, [this](const GitStashResult& r) {
            stashDone(r, core::tr("変更を退避しました"), core::tr("退避できませんでした"), false);
        });
    }

    void openStashes() {
        if (!repository_ || shell_.root().empty()) return;
        if (busyWithGit()) return refuse(core::tr("ほかの Git の操作が終わってから実行してください"));
        git_.stashList([this](GitStashList list) {
            if (!list.ok) return refuse(core::trf("退避の一覧を読めません: {}", oneLine(list.error)));
            if (busyWithGit()) return;
            if (list.stashes.empty()) return refuse(core::tr("退避した変更はありません"));
            const int64_t now = static_cast<int64_t>(std::time(nullptr));
            std::vector<ui::PickItem> items;
            for (const GitStash& st : list.stashes) {
                ui::PickItem item;
                item.text = st.message;
                const StashAge age = stashAge(now, st.time);
                item.detail = age.n == 0       ? core::tr("たった今")
                              : age.unit == 'm' ? core::trf("{} 分前", age.n)
                              : age.unit == 'h' ? core::trf("{} 時間前", age.n)
                                                : core::trf("{} 日前", age.n);
                item.right = stashRef(st.index);
                item.icon = ui::Icon::Git;
                items.push_back(std::move(item));
            }
            ui::PickOptions options;
            options.placeholder = core::tr("戻す退避を選ぶ");
            ui::pick(shell_.hwnd(), std::move(items), std::move(options), [this, stashes = std::move(list.stashes)](int index) {
                if (index < 0 || index >= static_cast<int>(stashes.size())) return;
                chooseStashAction(stashes[static_cast<size_t>(index)]);
            });
        });
    }

    void chooseStashAction(const GitStash& st) {
        const int b = ui::confirm(shell_.hwnd(), stashRef(st.index) + ": " + st.message,
                                  core::tr("適用: 退避を残したまま、変更を戻します。\n取り出し: 変更を戻し、きれいに戻せたときだけ退避を消します。\n"
                                           "衝突したときは、git の説明を出し、退避は残します。"),
                                  {core::tr("キャンセル"), core::tr("適用"), core::tr("取り出し"), core::tr("削除…")});
        if (b == 1) stashRun(StashOp::Apply, st);
        else if (b == 2) stashRun(StashOp::Pop, st);
        else if (b == 3) {
            if (ui::confirm(shell_.hwnd(), core::trf("退避 {} を削除しますか?", stashRef(st.index)),
                            core::trf("「{}」を削除します。変更は戻りません。この操作は元に戻せません。", st.message),
                            {core::tr("キャンセル"), core::tr("退避を削除する")}) == 1)
                stashRun(StashOp::Drop, st);
        }
    }

    void stashRun(StashOp op, const GitStash& st) {
        if (!repository_ || busyWithGit()) return;  // 確認の間に、ほかの操作が始まっていた
        shell_.editor().clearNotice("git");
        stashing_ = true;
        updatePushState();
        shell_.refreshCommands();
        panel_.setNote(core::tr("退避を操作しています…"), theme::textDim);
        git_.stashOp(op, st, [this, op](const GitStashResult& r) {
            const bool drop = op == StashOp::Drop;
            stashDone(r, op == StashOp::Apply ? core::tr("退避した変更を戻しました (退避は残っています)")
                         : op == StashOp::Pop ? core::tr("退避した変更を戻し、退避を消しました")
                                              : core::tr("退避を削除しました"),
                      drop ? core::tr("退避を削除できませんでした") : core::tr("退避した変更を戻せませんでした"), !drop);
        });
    }

    // ---- 変更の破棄 (1 ファイル) ----

    void discardSelected() {
        if (const GitEntry* e = panel_.selected()) discard(GitEntry(*e));
        else refuse(core::tr("破棄するファイルを一覧から選んでください"));
    }

    // 確認の文。何がなくなるか、元に戻せないことを必ず書く
    std::string discardDetail(const DiscardPlan& plan, const GitEntry& e) const {
        std::string text;
        switch (plan.kind) {
        case DiscardKind::Restore:
            text = core::tr("最後のコミット (HEAD) の状態に戻します。ステージ済みの変更も含め、このファイルの変更はすべて失われます。");
            break;
        case DiscardKind::RemoveNew:
            text = core::tr("このファイルは新しく追加されたもので、まだコミットにありません。破棄するとファイルが削除されます。");
            break;
        case DiscardKind::Rename:
            text = core::trf("名前の変更を取り消します。{} を削除し、{} を最後のコミットの状態で戻します。", e.path, e.oldPath);
            break;
        case DiscardKind::Delete:
            text = core::tr("このファイルは Git の管理外 (未追跡) です。破棄するとファイルが削除されます。");
            break;
        default: break;
        }
        text += std::string("\n") + core::tr("この操作は元に戻せません。");
        if (const editor::Document* d = shell_.editor().find(root_ / core::pathFromUtf8(e.path)); d && d->dirty())
            text += std::string("\n\n") + core::tr("エディターで開いていて、保存していない編集があります。その編集も失われます。");
        return text;
    }

    // 保存していない編集があれば、外での変更として帯が出る (読み直すかを選べる)。黙って古い内容を残すことはない
    void discard(GitEntry e) {
        if (!repository_ || shell_.root().empty()) return;
        if (busyWithGit()) return refuse(core::tr("ほかの Git の操作が終わってから破棄してください"));
        const DiscardPlan plan = planDiscard(e);
        switch (plan.kind) {
        case DiscardKind::Conflicted: return refuse(core::tr("先にターミナルで衝突を解決してください"));
        case DiscardKind::Directory: return refuse(core::tr("フォルダーや入れ子のリポジトリは破棄できません。ターミナルで操作してください"));
        case DiscardKind::UnsafePath: return refuse(core::tr("このパスの変更は破棄できません"));
        default: break;
        }
        const bool deletes = plan.deletes();
        if (ui::confirm(shell_.hwnd(), deletes ? core::trf("{} を削除しますか?", e.path) : core::trf("{} の変更を破棄しますか?", e.path),
                        discardDetail(plan, e), {core::tr("キャンセル"), deletes ? core::tr("削除する") : core::tr("破棄する")}) != 1)
            return;
        if (!repository_ || busyWithGit()) return;  // 確認の間に、ほかの操作が始まっていた
        shell_.editor().clearNotice("git");
        discarding_ = true;
        updatePushState();
        shell_.refreshCommands();
        panel_.setNote(core::trf("{} の変更を破棄しています…", e.path), theme::textDim);
        git_.discard(e, [this, e](const GitDiscardResult& r) {
            discarding_ = false;
            updatePushState();
            shell_.refreshCommands();
            if (r.ok) {
                history_.showOutput("");
                panel_.setNote(core::trf("{} の変更を破棄しました", e.path), theme::ok);
                shell_.editor().checkDisk({});
                reloadAllHeads();
                invalidateHistory();
            } else {
                panel_.setNote(core::tr("破棄できませんでした"), theme::error);
                history_.showOutput(r.output);
                shell_.showPanel("git", false);
                shell_.editor().showNotice({"git", core::trf("破棄できませんでした: {}", oneLine(r.output)), theme::error,
                                            {{core::tr("くわしく"), [this] { shell_.showPanel("git", true); }}}, nullptr});
            }
            refresh();
        });
    }

    // ---- GitHub のリポジトリを gh で作る ----

    void createRemote() {
        if (shell_.root().empty() || creatingRemote_) return;
        if (busyWithGit()) return refuse(core::tr("ほかの Git の操作が終わってから作成してください"));
        const auto name = ui::prompt(shell_.hwnd(), core::tr("GitHub のリポジトリ名"), defaultRepoName(shell_.root().filename().string()));
        if (!name) return;
        if (!isValidRepoName(*name)) return refuse(core::trf("リポジトリ名に使えない文字や形式です (英数字と . _ - のみ): {}", *name));
        const auto description = ui::prompt(shell_.hwnd(), core::tr("説明 (空でもかまいません)"), "");
        if (!description) return;
        std::vector<ui::PickItem> items;
        items.push_back({core::tr("非公開 (private)"), core::tr("自分だけが見られる"), "", ui::Icon::Git});
        items.push_back({core::tr("公開 (public)"), core::tr("だれでも見られる"), "", ui::Icon::Git});
        ui::PickOptions options;
        options.placeholder = core::tr("リポジトリの公開範囲");
        ui::pick(shell_.hwnd(), std::move(items), std::move(options), [this, name = *name, description = *description](int index) {
            if (index < 0 || index > 1) return;
            startCreateRemote({name, description, index == 0});
        });
    }

    void startCreateRemote(const GhCreateOptions& options) {
        if (busyWithGit()) return refuse(core::tr("ほかの Git の操作が終わってから作成してください"));
        shell_.editor().clearNotice("git");
        creatingRemote_ = true;
        shell_.refreshCommands();
        updatePushState();
        panel_.setNote(core::trf("GitHub に {} を作成しています…", options.name), theme::textDim);
        const project::Project* p = shell_.project();
        git_.createRemote(options, p ? p->environment() : core::currentEnvironment(), [this, options](const GitRemoteResult& r) {
            using Stage = GitRemoteResult::Stage;
            creatingRemote_ = false;
            updatePushState();
            shell_.refreshCommands();
            std::string error;
            switch (r.stage) {
            case Stage::Done: break;
            case Stage::NoGit: error = core::tr("git.exe が見つかりません"); break;
            case Stage::GhMissing:
                error = core::tr("GitHub CLI (gh) が見つかりません。https://cli.github.com/ から入れてください");
                break;
            case Stage::NotLoggedIn: error = core::tr("gh にログインしていません。ターミナルで gh auth login を実行してください"); break;
            case Stage::OriginExists: error = core::tr("リモート \"origin\" がすでにあるため、作成しませんでした"); break;
            case Stage::NameTaken: error = core::trf("{} はすでに GitHub にあります。別の名前にしてください", options.name); break;
            case Stage::InitFailed: error = core::trf("git init できませんでした: {}", oneLine(r.output)); break;
            case Stage::CreateFailed: error = core::trf("リポジトリを作成できませんでした: {}", oneLine(r.output)); break;
            case Stage::PushFailed:
                error = core::trf("リポジトリは作成しましたが、プッシュできませんでした: {}", oneLine(r.output));
                break;
            }
            if (r.stage == Stage::Done) {
                history_.showOutput("");
                panel_.setNote(r.pushed ? core::trf("GitHub に {} を作成し、プッシュしました", options.name)
                                        : core::trf("GitHub に {} を作成しました。コミットしてからプッシュしてください", options.name),
                               theme::ok);
                invalidateHistory();
            } else {
                panel_.setNote(error, theme::error);
                if (!r.output.empty()) history_.showOutput(r.output);
                shell_.editor().showNotice({"git", error, theme::error,
                                            {{core::tr("くわしく"), [this] { shell_.showPanel("git", true); }}}, nullptr});
            }
            updatePushState();
            refresh();
        });
    }

    void updatePushState() {
        // 追跡先が別の名前なら、送るときは「発行」になる (GitClient::makePush)
        const bool own = hasUpstream_ && upstream_.substr(upstream_.find('/') + 1) == branch_;
        panel_.setPushState({branch_, upstream_, hasRemote_, own, upstreamGone_, unpushedTotal_, behind_, pushing_, syncing_,
                             committing_ || switching_ || creatingRemote_ || discarding_ || stashing_});
        history_.setBusy(busyWithGit());
    }

    void push() {
        if (pushing_ || !repository_) return;
        if (committing_) return refuse(core::tr("コミットが終わってからプッシュしてください"));
        if (syncing_) return refuse(core::tr("フェッチ・プルが終わってからプッシュしてください"));
        if (discarding_) return refuse(core::tr("変更の破棄が終わってからプッシュしてください"));
        if (switching_) return refuse(core::tr("ブランチの切り替えが終わってからプッシュしてください"));
        if (creatingRemote_) return refuse(core::tr("GitHub への作成が終わってからプッシュしてください"));
        if (stashing_) return refuse(core::tr("変更の退避が終わってからプッシュしてください"));
        if (branch_.empty() || branch_ == "(detached)") return refuse(core::tr("ブランチにチェックアウトしていないためプッシュできません"));
        if (opened_ && !hasRemote_) return refuse(core::tr("リモートが設定されていません"));
        shell_.editor().clearNotice("git");
        pushing_ = true;
        updatePushState();
        shell_.refreshCommands();
        panel_.setNote("", theme::textDim);
        const project::Project* p = shell_.project();
        if (!git_.push(branch_, p ? p->environment() : core::currentEnvironment(), [this](const GitPushResult& r) {
                pushing_ = false;
                updatePushState();
                shell_.refreshCommands();
                if (r.ok) {
                    history_.showOutput("");
                    panel_.setNote(core::tr("正常にプッシュされました。"), theme::ok);
                    invalidateHistory();
                } else {
                    panel_.setNote(r.rejected ? core::tr("先にプルが必要です（ターミナルで git pull）") : core::tr("プッシュできませんでした"), theme::error);
                    std::string output = r.output;
                    if (r.rejected) {
                        if (!output.empty() && !output.ends_with('\n')) output += '\n';
                        output += core::tr("先にプルが必要です（ターミナルで git pull）");
                    }
                    history_.showOutput(output);
                    shell_.showPanel("git", false);
                    const std::string notice = r.rejected ? core::tr("プッシュできませんでした: 先にプルが必要です（ターミナルで git pull）")
                                                          : core::trf("プッシュできませんでした: {}", oneLine(r.output));
                    shell_.editor().showNotice({"git", notice, theme::error,
                                                {{core::tr("くわしく"), [this] { shell_.showPanel("git", true); }}}, nullptr});
                }
                refresh();
            })) {
            pushing_ = false;
            updatePushState();
            shell_.refreshCommands();
        }
    }

    // ---- フェッチとプル ----

    // push と同じ 1 本の列で動く。待っている間も、画面と編集は止まらない
    bool canStartSync() {
        if (!repository_ || shell_.root().empty() || syncing_) return false;
        if (pushing_) return refuse(core::tr("プッシュが終わってから実行してください")), false;
        if (committing_) return refuse(core::tr("コミットが終わってから実行してください")), false;
        if (switching_) return refuse(core::tr("ブランチの切り替えが終わってから実行してください")), false;
        if (creatingRemote_) return refuse(core::tr("GitHub への作成が終わってから実行してください")), false;
        if (stashing_) return refuse(core::tr("変更の退避が終わってから実行してください")), false;
        if (discarding_) return refuse(core::tr("変更の破棄が終わってから実行してください")), false;
        if (opened_ && !hasRemote_) return refuse(core::tr("リモートが設定されていません")), false;
        return true;
    }

    void beginSync(const std::string& note) {
        shell_.editor().clearNotice("git");
        syncing_ = true;
        updatePushState();
        shell_.refreshCommands();
        panel_.setNote(note, theme::textDim);
    }

    void endSync() {
        syncing_ = false;
        updatePushState();
        shell_.refreshCommands();
    }

    // 原因ごとの説明。git 自身の出力は、下のパネルにそのまま出す
    static std::string syncAdvice(SyncFailure f, bool pull) {
        switch (f) {
        case SyncFailure::Diverged:
            return core::tr("ローカルとリモートの履歴が分かれているため、fast-forward できません。何も変えていません。ターミナルでマージかリベースをしてください");
        case SyncFailure::WouldOverwrite:
            return core::tr("作業中の変更が上書きされるため、プルしませんでした。何も変えていません。コミットか退避をしてから、もう一度プルしてください");
        case SyncFailure::NoUpstream:
            return pull ? core::tr("追跡先のブランチが設定されていないため、プルできません (フェッチはできます)")
                        : core::tr("取得先が設定されていません");
        case SyncFailure::NoRemote: return core::tr("リモートが設定されていません");
        case SyncFailure::Auth: return core::tr("認証できませんでした。ターミナルで認証を済ませてから、もう一度試してください");
        case SyncFailure::Network: return core::tr("リモートに接続できませんでした。ネットワークを確かめてください");
        case SyncFailure::Other: break;
        }
        return {};
    }

    void syncFailed(const GitSyncResult& r, bool pull) {
        const std::string advice = syncAdvice(r.failure, pull);
        const std::string head = pull ? core::tr("プルできませんでした") : core::tr("フェッチできませんでした");
        const std::string notice = head + ": " + (advice.empty() ? oneLine(r.output) : advice);
        panel_.setNote(advice.empty() ? head : advice, theme::error);
        std::string output = r.output;
        if (!advice.empty()) {
            if (!output.empty() && !output.ends_with('\n')) output += '\n';
            output += advice;
        }
        history_.showOutput(output);
        shell_.showPanel("git", false);
        shell_.editor().showNotice({"git", notice, theme::error, {{core::tr("くわしく"), [this] { shell_.showPanel("git", true); }}}, nullptr});
    }

    void fetch() {
        if (!canStartSync()) return;
        beginSync(core::tr("フェッチしています…"));
        const project::Project* p = shell_.project();
        if (!git_.fetch(p ? p->environment() : core::currentEnvironment(), [this](const GitSyncResult& r) {
                endSync();
                if (r.ok) {
                    history_.showOutput(r.output);
                    panel_.setNote(r.changed ? core::tr("フェッチしました。新しい更新があります") : core::tr("フェッチしました。新しい更新はありません"), theme::ok);
                    invalidateHistory();
                } else {
                    syncFailed(r, false);
                }
                refresh();
            }))
            endSync();
    }

    // 作業ツリーが書き換わるので、プルで変わったファイルは、外での変更として取り込む (ブランチの切り替えと同じ)
    void pull() {
        if (!canStartSync()) return;
        if (branch_.empty() || branch_ == "(detached)") return refuse(core::tr("ブランチにチェックアウトしていないためプルできません"));
        if (upstream_.empty() || upstreamGone_) return refuse(core::tr("追跡先のブランチが設定されていないため、プルできません (フェッチはできます)"));
        beginSync(core::tr("プルしています…"));
        const project::Project* p = shell_.project();
        if (!git_.pull(branch_, p ? p->environment() : core::currentEnvironment(), [this](const GitSyncResult& r) {
                endSync();
                if (r.ok) {
                    history_.showOutput(r.output);
                    panel_.setNote(!r.changed ? core::tr("すでに最新です")
                                   : r.commits > 0 ? core::trf("プルしました ({} 件のコミットを取り込みました)", r.commits)
                                                   : core::tr("プルしました"),
                                   theme::ok);
                    shell_.editor().checkDisk({});
                    reloadAllHeads();
                    invalidateHistory();
                } else {
                    syncFailed(r, true);
                }
                refresh();
            }))
            endSync();
    }

    void refuse(const std::string& why) { panel_.setNote(why, theme::error); }

    static std::string oneLine(std::string s) {  // 帯は 1 行
        std::erase(s, '\r');
        std::ranges::replace(s, '\n', ' ');
        return s;
    }

    // ---- テスト ----

    json::Value testState() const {
        auto entries = json::Value::makeArray();
        for (const GitEntry& e : panel_.entries()) {
            auto o = json::Value::makeObject();
            o.set("path", e.path).set("status", std::string(1, gitMark(e))).set("checked", panel_.isChecked(e.path));
            entries.push(std::move(o));
        }
        std::string diff = history_.diff();
        if (size_t n = 8000; diff.size() > n) {
            while (n > 0 && (static_cast<unsigned char>(diff[n]) & 0xC0) == 0x80) --n;
            diff.resize(n);
        }
        auto subjects = json::Value::makeArray();
        for (const auto& s : history_.topSubjects(10)) subjects.push(s);
        auto hist = json::Value::makeObject();
        hist.set("rows", history_.rowCount())
            .set("selected", history_.selectedRow())
            .set("selectedHash", history_.selectedHash())
            .set("subjects", std::move(subjects))
            .set("columns", history_.maxColumns());

        auto unpushed = json::Value::makeArray();
        for (const GitCommit& c : unpushed_) unpushed.push(c.subject);

        auto r = json::Value::makeObject();
        r.set("branch", branch_)
            .set("upstream", upstream_)
            .set("pushing", pushing_)
            .set("syncing", syncing_)
            .set("discarding", discarding_)
            .set("switching", switching_)
            .set("stashing", stashing_)
            .set("committing", committing_)
            .set("amend", panel_.amending())
            .set("message", panel_.message())
            .set("unpushed", std::move(unpushed))
            .set("entries", std::move(entries))
            .set("diff", diff)
            .set("output", history_.output());
        const GitEntry* e = panel_.selected();
        return r.set("selected", e ? e->path : "").set("history", std::move(hist));
    }

    json::Value testOp(const json::Value& v) {
        if (v.find("fetch")) {
            fetch();
            return json::Value::makeObject();
        }
        if (v.find("pull")) {
            pull();
            return json::Value::makeObject();
        }
        if (const json::Value* a = v.find("amend")) {
            panel_.setAmending(a->truthy());
            amendToggled();
            return json::Value::makeObject();
        }
        if (const json::Value* m = v.find("setMessage")) {
            panel_.setMessage(m->str());
            return json::Value::makeObject();
        }
        if (v.find("commit")) {
            commit();
            return json::Value::makeObject();
        }
        if (const json::Value* m = v.find("stash")) {
            stashSave(m->str());
            return json::Value::makeObject();
        }
        if (const json::Value* st = v.find("stashOp")) {  // 一覧を読んで、番号の退避に操作する (確認は出さない)
            const std::string op = st->str();
            const int index = v.find("index") ? v["index"].integer() : 0;
            git_.stashList([this, op, index](GitStashList list) {
                const auto it = std::ranges::find(list.stashes, index, &GitStash::index);
                if (!list.ok || it == list.stashes.end()) return;
                stashRun(op == "pop" ? StashOp::Pop : op == "drop" ? StashOp::Drop : StashOp::Apply, *it);
            });
            return json::Value::makeObject();
        }
        if (const json::Value* b = v.find("switchBranch")) {
            switchTo(b->str(), v.find("create") && v["create"].truthy());
            return json::Value::makeObject();
        }
        if (const json::Value* h = v.find("historySelect")) {
            const bool ok = h->isNumber() ? history_.selectRow(h->integer()) : history_.selectByHashOrSubject(h->str());
            auto r = json::Value::makeObject();
            return ok ? r : r.set("error", "履歴にない");
        }
        if (const json::Value* u = v.find("unpushedSelect")) {
            const bool ok = panel_.selectUnpushed(u->str());
            auto r = json::Value::makeObject();
            return ok ? r : r.set("error", "未プッシュ一覧にない");
        }
        const bool found = v.find("select") ? panel_.select(v["select"].str()) : panel_.check(v["check"].str(), v["value"].truthy());
        auto r = json::Value::makeObject();
        return found ? r : r.set("error", "一覧にない");
    }

    struct DocDiff {
        std::optional<std::string> head;
        std::unique_ptr<Timer> timer;
    };
    Shell& shell_;
    GitPanel panel_;
    GitHistoryPanel history_;
    Timer timer_, first_;
    fs::path root_, watched_;
    std::string branch_, upstream_, ahead_, diffTarget_, amendLoaded_, amendDraft_;
    std::vector<GitCommit> unpushed_;
    int unpushedTotal_ = 0, behind_ = 0;
    bool hasRemote_ = false, hasUpstream_ = false, upstreamGone_ = false;
    bool started_ = false, opened_ = false, running_ = false, again_ = false, repository_ = false, committing_ = false, pushing_ = false, syncing_ = false, discarding_ = false, switching_ = false, creatingRemote_ = false, stashing_ = false;
    bool noteIsStatus_ = false, showingCommit_ = false;
    bool historyOpened_ = false, historyDirty_ = true, historyLoading_ = false, historyHasMore_ = false, historyReloadQueued_ = false;
    int historyLoaded_ = 0, logGen_ = 0;
    std::unique_ptr<core::DirWatcher> watcher_;
    std::map<editor::Document*, DocDiff> docDiffs_;
    std::map<std::string, std::unique_ptr<editor::DiffView>> diffTabs_;
    std::shared_ptr<bool> diffAlive_ = std::make_shared<bool>(true);
    GitClient git_;
    editor::Worker diffWorker_;  // 最初に止まるよう最後に置く
};

}  // namespace

std::unique_ptr<Feature> makeGitFeature(Shell& shell) { return std::make_unique<GitFeature>(shell); }

}  // namespace app
