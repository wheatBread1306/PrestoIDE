// エージェントワークスペース (feature_agents.cpp) のうち、ウィンドウに依存しない純粋な処理と git 操作
#pragma once
#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/json.h"
#include "core/process.h"

namespace app {

constexpr uint64_t kAgentWaitingThresholdMs = 5000;

enum class AgentStatus {
    Running,
    WaitingInput,
    Exited,
};

struct AgentDiffStat {
    int files = 0;
    int added = 0;
    int deleted = 0;
};

struct AgentDiffFile {
    char status = 'M';  // 'A', 'M', 'D', 'R', 'C', '?'
    std::string path;
    std::string oldPath;
    bool untracked = false;
};

struct AgentTask {
    std::string id;
    std::string name;
    std::string branch;
    std::string baseBranch;
    std::filesystem::path worktree;
    std::string toolId;       // "claude", "codex", "agy", "shell"
    std::string toolName;
    std::string toolCommand;  // 空ならシェルだけ
    std::string parentName;   // 分岐元のタスク名 (ルートなら空)
    std::string forkedPrompt; // 分岐した発言の文の先頭 (ルートなら空)
    std::string sessionId;    // 紐づく会話 ID (任意)

    // 実行中のみの状態 (保存しない)
    std::string terminalId;
    AgentStatus status = AgentStatus::Exited;
    AgentDiffStat diff;
    bool hasUncommitted = false;
    int uncommittedFiles = 0;
    int aheadCommits = 0;
};

struct PorcelainEntry {
    char index = ' ';
    char work = ' ';
    std::string path;
    std::string origPath;
};

struct WorktreeInfo {
    std::filesystem::path path;
    std::string head;
    std::string branch;  // refs/heads/ を除いたブランチ名
    bool bare = false;
    bool detached = false;
};

// ---- 純粋関数 ----

// ブランチ名・フォルダー名に使えない文字を '-' に置換し、前後の '-' / '.' を整える
std::string sanitizeAgentName(std::string_view raw);

// サニタイズ済み名前からブランチ名 ("agent/<name>") を作る
std::string agentBranchName(std::string_view sanitizedName);

// リポジトリの根から worktree の親フォルダー (<parent>/<repo>.worktrees) を返す
std::filesystem::path agentWorktreesRoot(const std::filesystem::path& repoRoot);

// 既存の名前・ブランチ・ディスク上のフォルダーと重ならない名前と worktree パスを決める (-2, -3, ... を付与)
// rawName がサニタイズ後に空になる場合は空の名前を返す
std::pair<std::string, std::filesystem::path> allocateAgentNameAndWorktree(
    const std::filesystem::path& repoRoot,
    std::string_view rawName,
    const std::vector<std::string>& existingNames,
    const std::vector<std::string>& existingBranches);

// 分岐タスクの既定名 ("<元の名前>-fork-<n>" をブランチに使える形にしたもの) を返す
std::string defaultForkAgentName(const std::filesystem::path& repoRoot,
                                 std::string_view parentName,
                                 const std::vector<std::string>& existingNames,
                                 const std::vector<std::string>& existingBranches);

// タスク一覧を親子関係の木の順 (親の直下に子を字下げ) に並べ替える
struct AgentTaskTreeNode {
    size_t index = 0;
    int depth = 0;
};
std::vector<AgentTaskTreeNode> buildAgentTaskTree(const std::vector<AgentTask>& tasks);

// ターミナルの生存状態と最後の出力時刻から状態を判定する
AgentStatus computeAgentStatus(bool terminalAlive,
                               uint64_t lastOutputMs,
                               uint64_t nowMs,
                               uint64_t thresholdMs = kAgentWaitingThresholdMs);

// タスク一覧の JSON 保存・復元
json::Value serializeAgentTasks(const std::vector<AgentTask>& tasks);
std::vector<AgentTask> deserializeAgentTasks(const json::Value& value);

// git 出力のパース
AgentDiffStat parseGitNumstat(std::string_view output);
std::vector<PorcelainEntry> parseGitStatusPorcelainV1Z(std::string_view output);
std::vector<WorktreeInfo> parseGitWorktreeListPorcelain(std::string_view output);
std::vector<AgentDiffFile> parseGitDiffNameStatusZ(std::string_view output);

// worktree 内のジャンクション・シンボリックリンクだけを先に外す (リンク先は消さない)。外した個数を返す
int removeReparsePointsInDir(const std::filesystem::path& dir);

// ---- git 子プロセス操作 (裏スレッドまたはテストから呼ぶ) ----

std::filesystem::path findGitExe(const core::Environment& search);

struct GitCmdResult {
    bool started = false;
    bool timedOut = false;
    int exitCode = -1;
    std::string out;
    std::string err;
    bool ok() const { return started && !timedOut && exitCode == 0; }
    std::string combinedOutput() const;
};

GitCmdResult runGitSync(const std::filesystem::path& gitExe,
                        const std::filesystem::path& cwd,
                        const std::vector<std::wstring>& args,
                        bool readOnly = false,
                        DWORD timeoutMs = 60000);

struct GitRepoInfo {
    bool gitFound = false;
    bool isRepo = false;
    std::filesystem::path root;
    std::string currentBranch;
    std::vector<std::string> branches;
    std::string error;
};

GitRepoInfo queryGitRepoInfo(const std::filesystem::path& folder, const core::Environment& search);

GitCmdResult gitCreateWorktree(const std::filesystem::path& gitExe,
                               const std::filesystem::path& repoRoot,
                               const std::string& branch,
                               const std::filesystem::path& worktreePath,
                               const std::string& baseBranch);

// 元の worktree の今の状態 (未コミット変更があれば git stash create、なければ HEAD) から新しい worktree を作る。
// 元の worktree は変更しない
GitCmdResult gitCreateWorktreeFromCurrentState(const std::filesystem::path& gitExe,
                                               const std::filesystem::path& repoRoot,
                                               const std::filesystem::path& sourceWorktree,
                                               const std::string& newBranch,
                                               const std::filesystem::path& newWorktreePath);

struct WorktreeSummary {
    bool ok = false;
    AgentDiffStat diff;
    bool hasUncommitted = false;
    int uncommittedFiles = 0;
    int aheadCommits = 0;
};

WorktreeSummary queryWorktreeSummary(const std::filesystem::path& gitExe,
                                     const std::filesystem::path& worktreePath,
                                     const std::string& baseBranch);

struct WorktreeChangedFiles {
    bool ok = false;
    std::string mergeBase;
    std::vector<AgentDiffFile> files;
    std::string error;
};

WorktreeChangedFiles queryWorktreeChangedFiles(const std::filesystem::path& gitExe,
                                               const std::filesystem::path& worktreePath,
                                               const std::string& baseBranch);

std::string gitShowFileAtCommit(const std::filesystem::path& gitExe,
                                const std::filesystem::path& worktreePath,
                                const std::string& commit,
                                const std::string& relPath);

GitCmdResult gitCommitAll(const std::filesystem::path& gitExe,
                          const std::filesystem::path& worktreePath,
                          const std::string& message);

struct GitMergeResult {
    bool ok = false;
    bool conflicted = false;
    std::string output;
};

GitMergeResult gitMergeNoFf(const std::filesystem::path& gitExe,
                            const std::filesystem::path& repoRoot,
                            const std::string& branch);

struct GitDiscardResult {
    bool ok = false;
    int removedLinks = 0;
    std::string output;
};

GitDiscardResult gitRemoveWorktreeAndBranch(const std::filesystem::path& gitExe,
                                            const std::filesystem::path& repoRoot,
                                            const std::filesystem::path& worktreePath,
                                            const std::string& branch);

}  // namespace app
