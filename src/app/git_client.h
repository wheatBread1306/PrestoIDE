// git.exe を裏のスレッドで動かす。仕事は 1 本の列に並べるので、状態の取得とコミットが重なることはない。
// 返事は Post 経由で、破棄した後には来ない
#pragma once
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "app/git_core.h"
#include "core/post.h"
#include "core/process.h"
#include "editor/worker.h"

namespace app {

struct GitSnapshot {
    bool repository = false;  // git.exe が無いときも false
    bool full = false;        // status.entries と ahead / behind も読んだ。false なら枝の名前だけ
    std::filesystem::path root, gitDir;
    GitStatus status;
    bool hasRemote = false;           // リモートが 1 つ以上ある
    bool hasUpstream = false;         // 追跡先が設定されている
    bool upstreamGone = false;        // 追跡先の設定はあるがリモートの枝が消えている
    std::vector<GitCommit> unpushed;  // 未 push のコミット (最大 200 件)
    int unpushedTotal = 0;            // 未 push の正確な件数
    std::string error;                // リポジトリなのに読めなかった理由
};
struct GitCommitResult {
    bool ok = false;
    std::string output;  // 失敗したときに見せるもの (git の出力のまま)
};
struct GitAmendInfo {
    bool ok = false;
    AmendInputs inputs;
    std::string message;  // 直前のコミットのメッセージ (git log -1 --format=%B)
    std::string error;    // ok でないときの理由
};
struct GitPushResult {
    bool ok = false;
    bool rejected = false;  // 送り先が進んでいて拒否された
    std::string output;     // 失敗したときに見せるもの (git の出力のまま)
};
struct GitSyncResult {
    bool ok = false;
    SyncFailure failure = SyncFailure::Other;  // ok でないときの原因
    bool changed = false;                      // フェッチなら新しい参照が来た。プルなら HEAD が進んだ
    int commits = 0;                           // プルで取り込んだコミットの数
    std::string output;                        // git の出力のまま (失敗の説明と、プルで何が変わったか)
};
struct GitDiscardResult {
    bool ok = false;
    std::string output;  // 失敗したときに見せるもの (git の出力のまま、または断った理由)
};
struct GitBranchList {
    bool ok = false;
    std::vector<GitBranch> branches;
    std::string error;
};
struct GitStashList {
    bool ok = false;
    std::vector<GitStash> stashes;  // 新しいものが先
    std::string error;
};
struct GitStashResult {
    bool ok = false;
    bool nothing = false;  // 退避する変更がなかった (ok のとき)
    std::string output;    // 失敗したときに見せるもの (git の出力のまま、または断った理由)
};
struct GitSwitchResult {
    bool ok = false;
    std::string output;  // 失敗したときに見せるもの (git の出力のまま)
};
struct GitDeleteBranchResult {
    bool ok = false;
    bool notMerged = false;  // 未マージのため -d で拒否された
    std::string output;
};
struct GitRemoteResult {
    enum class Stage { Done, NoGit, GhMissing, NotLoggedIn, OriginExists, NameTaken, InitFailed, CreateFailed, PushFailed };
    Stage stage = Stage::CreateFailed;
    bool initialized = false;  // git init をした
    bool pushed = false;       // 最初の push まで済んだ
    bool hasCommits = false;
    std::string output;  // 失敗したときに見せるもの (git / gh の出力のまま)
};
struct GitHeadContent {
    bool tracked = false;  // HEAD に存在してテキストとして読めたときだけ true
    std::string text;      // UTF-8 に変換済み
};
struct GitLogPage {
    bool ok = false;
    bool hasMore = false;
    std::vector<GitCommit> commits;
    std::string error;
};

class GitClient {
public:
    GitClient(std::filesystem::path folder, core::Post post);
    ~GitClient();  // 動いている git は止める

    // search は git.exe を探す環境 (見つかるまでの間だけ使う)
    void status(bool full, core::Environment search, std::function<void(GitSnapshot)> done);
    // 続けて呼ぶと、まだ始まっていない古い方は捨てる (返事は来ない)
    void diff(GitEntry entry, std::function<void(std::string)> done);
    // 履歴を skip 件目から count 件読む
    void log(int skip, int count, core::Environment search, std::function<void(GitLogPage)> done);
    // コミットの情報と差分。diff() と同じように古い要求は捨てる
    void showCommit(std::string hash, std::function<void(std::string)> done);
    // 今の状態を読み直し、paths にあるものだけをコミットする
    void commit(std::vector<std::string> paths, std::string message, std::function<void(GitCommitResult)> done);
    // 直前のコミットを読む (メッセージ、マージか、push 済みか)。amend の前の判断に使う
    void amendInfo(std::function<void(GitAmendInfo)> done);
    // paths (空でもよい) を直前のコミットに足し、メッセージを message にして git commit --amend する。force push はしない
    void amend(std::vector<std::string> paths, std::string message, std::function<void(GitCommitResult)> done);
    // 今のブランチを別スレッドで push する。実行中なら始めず false を返す
    // branch は画面に出ているブランチ。今のものと違っていたら送らない
    bool push(std::string branch, core::Environment search, std::function<void(GitPushResult)> done);
    // リモートから取ってくる (作業ツリーは変えない)。push と同じ 1 本の列で動くので、プッシュ中などは始めず false を返す。
    // 対話は止めてあるので、認証が要るときは待たずに失敗する
    bool fetch(core::Environment search, std::function<void(GitSyncResult)> done);
    // git pull --ff-only。マージもリベースもしない。fast-forward できなければ何も変えずに失敗する。実行中なら false
    // branch は画面に出ているブランチ。今のものと違っていたら実行しない
    bool pull(std::string branch, core::Environment search, std::function<void(GitSyncResult)> done);
    // ローカルのブランチの一覧
    void branches(core::Environment search, std::function<void(GitBranchList)> done);
    // git switch。create なら今の HEAD (startPoint があればそのコミット) から作って切り替える。作業中の変更で失敗しても、強制はしない
    void switchBranch(std::string name, bool create, std::function<void(GitSwitchResult)> done, std::string startPoint = {});
    // 指定コミットへ detached HEAD で切り替える
    void checkoutCommit(std::string hash, std::function<void(GitSwitchResult)> done);
    // リモート追跡ブランチを切り替える (同名ローカルがあればそちらへ、なければ --track で作成)
    void checkoutRemoteBranch(std::string remoteRef, std::string localName, std::function<void(GitSwitchResult)> done);
    // ローカルブランチを削除する (force なら -D、そうでなければ -d)
    void deleteBranch(std::string name, bool force, std::function<void(GitDeleteBranchResult)> done);
    // 1 ファイルの変更を捨てる。実行の直前に状態を読み直し、entry と違っていたら (画面が古い) 何もせず失敗する。
    // 触るのは entry のパスだけ。リポジトリ全体の reset / checkout / clean はしない
    void discard(GitEntry entry, std::function<void(GitDiscardResult)> done);
    // 退避の一覧 (新しいものが先)
    void stashList(std::function<void(GitStashList)> done);
    // 変更 (未追跡も含む) を退避して作業ツリーをきれいにする。変更がなければ何もせず nothing
    void stash(std::string message, std::function<void(GitStashResult)> done);
    // 実行の直前に一覧を読み直し、expected (番号、時刻、説明) と同じものがなければ何もせず失敗する。
    // apply は退避を残す。pop は、きれいに適用できたときだけ消す (衝突したら残る)。drop は消す。force はしない
    void stashOp(StashOp op, GitStash expected, std::function<void(GitStashResult)> done);
    // gh でリモートを作る: (リポジトリでなければ git init) → gh repo create で origin を足す → コミットがあれば push。
    // gh の保存済みログインを使う。origin が既にあれば何も変えない
    void createRemote(GhCreateOptions options, core::Environment search, std::function<void(GitRemoteResult)> done);
    // HEAD にあるファイルの中身を読む (未追跡・新規・バイナリ・リポジトリ外は tracked = false)
    void showHead(std::filesystem::path file, core::Environment search, std::function<void(GitHeadContent)> done);

private:
    struct Output {
        bool started = false, timedOut = false, tooLarge = false;
        int exitCode = -1;
        std::string out, err;
        bool ok() const { return started && !timedOut && !tooLarge && exitCode == 0; }
        std::string text() const;  // 失敗の説明に使う
    };
    struct Run {
        std::filesystem::path cwd;
        std::vector<std::wstring> args;
        std::string input;
        bool readOnly = true;       // index を書き直させない
        DWORD timeoutMs = 60000;
        size_t limit = SIZE_MAX;    // 標準出力がこれを超えたら止める
        std::filesystem::path exe;  // 空なら exe_ を使う
    };
    // push / fetch / pull の 1 本の列。動いていれば始めず false
    bool startNet(std::function<GitSyncResult()> work, std::function<void(GitSyncResult)> done);
    template <class T>
    void add(std::function<T()> work, std::function<void(T)> done);
    // ---- 以下は裏のスレッドだけ ----
    Output run(const Run& r);
    bool locate(const core::Environment& search);
    GitSnapshot readStatus(bool full, const core::Environment& search);
    void readUnpushed(GitSnapshot& s);
    std::string readDiff(const GitEntry& e);
    GitLogPage readLog(int skip, int count, const core::Environment& search);
    std::string readCommitDiff(const std::string& hash);
    GitHeadContent readHead(const std::filesystem::path& file, const core::Environment& search);
    GitBranchList readBranches(const core::Environment& search);
    GitSwitchResult makeSwitch(const std::string& name, bool create, const std::string& startPoint = {});
    GitSwitchResult makeCheckoutCommit(const std::string& hash);
    GitSwitchResult makeCheckoutRemoteBranch(const std::string& remoteRef, const std::string& localName);
    GitDeleteBranchResult makeDeleteBranch(const std::string& name, bool force);
    GitRemoteResult makeRemote(const GhCreateOptions& options, const core::Environment& search);
    GitDiscardResult makeDiscard(const GitEntry& expected);
    GitStashList readStashes();
    GitStashResult makeStash(const std::string& message);
    GitStashResult makeStashOp(StashOp op, const GitStash& expected);
    GitCommitResult makeCommit(const std::vector<std::string>& paths, const std::string& message, bool amend = false);
    GitAmendInfo readAmendInfo();
    GitSyncResult makeFetch(const core::Environment& search);
    GitSyncResult makePull(const std::string& expected, const core::Environment& search);
    // 取得などで使う git.exe と root_ を決める。見つからなければ説明を返す
    std::string prepare(const core::Environment& search, std::filesystem::path& exe, std::filesystem::path& root);
    GitPushResult makePush(const std::string& expected, const core::Environment& search);
    std::string wholeFile(const std::string& path) const;

    const std::filesystem::path folder_;
    const core::Post post_;
    std::filesystem::path exe_, root_, gitDir_;  // 変更は worker_ だけ。exe_ と root_ は m_ 越しに pushThread_ も読む

    std::mutex m_;
    std::condition_variable cv_;
    bool stop_ = false;
    bool pushing_ = false;
    unsigned latestDiff_ = 0;
    std::shared_ptr<int> alive_ = std::make_shared<int>(0);  // UI スレッドだけが確かめる
    std::thread pushThread_;                                 // ~GitClient で止めて join する
    editor::Worker worker_;                                  // 最初に破棄する
};

}  // namespace app
