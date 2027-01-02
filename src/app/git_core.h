// git の出力の解析 (git_core.cpp、tests/ui_git_test.cpp)
#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace app {

struct GitEntry {
    std::string path;               // リポジトリの根からの相対、'/' 区切り、UTF-8
    std::string oldPath;            // 名前の変更のときだけ
    char index = '.', work = '.';   // porcelain v2 の XY (M A D R U など)。未追跡は両方 '?'
    bool conflicted = false;        // u の行
};
struct GitStatus {
    std::string branch;    // 切り離されているときは "(detached)"
    std::string upstream;  // 追跡先 (例: "origin/main")。無ければ空
    bool unborn = false;   // まだ 1 つもコミットがない (# branch.oid (initial))
    bool hasAb = false;    // # branch.ab があった (追跡先の参照が実在する)
    int ahead = 0, behind = 0;
    std::vector<GitEntry> entries;  // 出力の順
};
struct GitRef {
    enum class Kind { Head, Local, Remote, Tag, Other } kind = Kind::Other;
    std::string name;
};
struct GitBranch {
    std::string name;
    std::string upstream;  // 追跡先。無ければ空
    bool current = false;
};
struct GitCommit {
    std::string hash;
    std::vector<std::string> parents;
    std::vector<GitRef> refs;
    std::string author;
    int64_t time = 0;  // UNIX 秒 (%ct)
    std::string subject;
    bool head = false;
};

// git status --porcelain=v2 --branch -z の出力。知らない行は飛ばす
GitStatus parseStatus(std::string_view out);
// git log --decorate=full -z --format=%H%x1f%P%x1f%D%x1f%an%x1f%ct%x1f%s の出力
std::vector<GitCommit> parseLog(std::string_view out);
// git branch --format=%(HEAD)%1f%(refname:short)%1f%(upstream:short) の出力。切り離し中の行は飛ばす
std::vector<GitBranch> parseBranches(std::string_view out);
// リモート追跡ブランチ名 (例: "origin/main") からローカル名 ("main") を取り出す。使えない形なら空
std::string remoteBranchLocalName(std::string_view remoteRef);
// git branch -d が未マージで拒否した出力か
bool isBranchNotMerged(std::string_view out);
// コミットハッシュとして使えるか (長さ 4〜64 の 16 進数)
bool isValidCommitHash(std::string_view hash);
// 新しいブランチの名前として使えるか (git check-ref-format --branch と同じ決まり。先頭の "-" も不可)
bool isValidBranchName(std::string_view name);
// git push の失敗出力が「送り先が進んでいて拒否」か
bool isPushRejected(std::string_view out);

// ---- GitHub CLI (gh) でリモートを作る。ここは純粋な判断だけで、gh は動かさない ----

// GitHub のリポジトリ名として使えるか (英数字と . _ - だけ、100 文字まで、"." ".." ".git で終わる" は不可)
bool isValidRepoName(std::string_view name);
// フォルダ名から、リポジトリ名の初期値を作る。使えない文字は "-" にする
std::string defaultRepoName(std::string_view folderName);
struct GhCreateOptions {
    std::string name, description;
    bool isPrivate = true;
};
// gh repo create の引数 ("gh" 自身は含めない)。今のフォルダを --source にして origin を足させる。push は別の手順
std::vector<std::string> ghCreateArgs(const GhCreateOptions& o);
struct GhAuth {
    bool loggedIn = false;
    std::string account;  // "Logged in to github.com account NAME" の NAME。読めなければ空
};
// gh auth status の終了コードと出力。終了コード 0 のときだけログイン済み
GhAuth parseGhAuthStatus(int exitCode, std::string_view out);
enum class GhFailure { Other, NameTaken, NotLoggedIn };
// gh repo create が失敗したときの出力から原因を分ける
GhFailure classifyGhCreateFailure(std::string_view out);
enum class RemoteStep { Init, Create, Push };
struct RemotePlan {
    bool originExists = false;       // true なら何もしない (今ある origin は上書きしない)
    std::vector<RemoteStep> steps;   // 順番に行う
};
// リポジトリでなければ git init、リモートを作り、コミットが 1 つでもあれば push する
RemotePlan planRemote(bool isRepository, bool hasOrigin, bool hasCommits);

// ---- フェッチとプル。ここも純粋な判断だけ ----

// git fetch / git pull --ff-only が失敗したときの原因
enum class SyncFailure { Other, Diverged, WouldOverwrite, NoUpstream, NoRemote, Auth, Network };
// 失敗したときの git の出力 (標準エラーと標準出力) から原因を分ける
SyncFailure classifySyncFailure(std::string_view out);
struct SyncInputs {
    bool hasRemote = false;
    bool hasUpstream = false;  // 追跡先が設定されていて、リモートの枝も実在する
    bool detached = false;
    bool busy = false;  // フェッチ・プル・プッシュ・コミットなど、ほかの Git の操作が動いている
};
struct SyncButtons {
    bool fetch = false, pull = false;
};
// フェッチはリモートがあれば、プルは追跡先のあるブランチだけ。操作が動いている間はどちらも押せない
SyncButtons syncButtons(const SyncInputs& in);

// ---- 変更の破棄 (1 ファイル)。ここも純粋な判断だけで、git は動かさない ----

// 破棄のしかた。Restore は HEAD の内容に戻す。RemoveNew は HEAD にない (新規に追加した) ファイルで、消える。
// Rename は名前の変更で、元の名前を戻して新しい名前を消す。Delete は未追跡で、消える。残りは断る理由
enum class DiscardKind { Restore, RemoveNew, Rename, Delete, Conflicted, Directory, UnsafePath };
struct DiscardPlan {
    DiscardKind kind = DiscardKind::UnsafePath;
    std::vector<std::string> paths;  // 触るパス (Rename は元の名前と新しい名前の 2 つ)。断るときは空
    bool refused() const { return kind == DiscardKind::Conflicted || kind == DiscardKind::Directory || kind == DiscardKind::UnsafePath; }
    bool deletes() const { return kind == DiscardKind::RemoveNew || kind == DiscardKind::Delete; }  // ファイルがなくなる
};
// リポジトリの根からの相対パスとして安全か ('/' 区切り。空、絶対パス、ドライブ、".." や "." や空の要素、.git の中、末尾の '/' は不可)
bool isSafeRepoPath(std::string_view path);
// 状態の 1 行から、どう破棄するか。衝突、ディレクトリ (入れ子のリポジトリ)、安全でないパスは断る
DiscardPlan planDiscard(const GitEntry& e);
// git に渡す引数 ("git" 自身は含めない)。パスは必ず 1 つずつ "--" の後ろに置き、リテラルとして扱わせる。断る計画では空
std::vector<std::string> discardArgs(const DiscardPlan& plan);

// ---- 直前のコミットの修正 (amend)。ここも純粋な判断だけ ----

struct AmendInputs {
    bool hasCommit = false;  // HEAD にコミットがある
    bool isMerge = false;    // HEAD が親を 2 つ以上持つ (マージコミット)
    bool pushed = false;     // HEAD がどれかのリモート追跡ブランチから辿れる (git branch -r --contains HEAD が空でない)
};
// NoCommit と Merge は断る。Pushed は、直すと force push が要るので、確認を出してからなら進める。Ok はそのまま進める
enum class AmendDecision { Ok, NoCommit, Merge, Pushed };
AmendDecision planAmend(const AmendInputs& in);

// ---- 変更の退避 (stash)。ここも純粋な判断だけ ----

struct GitStash {
    int index = 0;        // stash@{index}
    int64_t time = 0;     // UNIX 秒 (%ct)
    std::string message;  // 一覧に出す説明 (%gs。"On main: メッセージ" など)
};
// git stash list --format=%gd%x1f%ct%x1f%gs の出力。%gd が stash@{数字} の形でない行は飛ばす
std::vector<GitStash> parseStashList(std::string_view out);
// 一覧にある番号か。ユーザーの文字ではなく、解析した一覧の番号だけを git に渡すための検査
bool isStashIndexInList(const std::vector<GitStash>& list, int index);
// "stash@{N}"。index は isStashIndexInList を通ったものだけ
std::string stashRef(int index);
// 退避の操作
enum class StashOp { Apply, Pop, Drop };
// git に渡す引数 ("git" 自身は含めない)。list になければ空。force や --index は付けない
std::vector<std::string> stashArgs(StashOp op, const std::vector<GitStash>& list, int index);
// git stash push の引数。未追跡も含める (-u)。message が空なら -m は付けない。message は -m の値としてだけ渡す
std::vector<std::string> stashPushArgs(const std::string& message);
// 経過時間を、数と単位 ('m' 分、'h' 時間、'd' 日) にする。1 分に満たなければ n = 0
struct StashAge {
    int n = 0;
    char unit = 'm';
};
StashAge stashAge(int64_t now, int64_t then);

}  // namespace app
