// エージェントワークスペースの単体テスト (名前・パス規則、状態判定、JSON 保存復元、git 出力パース、一時リポジトリでの実操作)
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "app/agents_logic.cpp"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

struct TempDir {
    fs::path path;
    explicit TempDir(const wchar_t* tag) {
        path = fs::temp_directory_path() /
               (std::wstring(L"prestoide_agents_") + tag + L"_" + std::to_wstring(GetCurrentProcessId()));
        std::error_code ec;
        app::removeReparsePointsInDir(path);
        fs::remove_all(path, ec);
        fs::create_directories(path, ec);
    }
    ~TempDir() {
        std::error_code ec;
        app::removeReparsePointsInDir(path);
        fs::remove_all(path, ec);
    }
};

void writeText(const fs::path& p, std::string_view text) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(text.data(), static_cast<std::streamsize>(text.size()));
}

std::string readText(const fs::path& p) {
    return core::readFile(p).value_or(std::string());
}

}  // namespace

TEST_CASE("sanitizeAgentName / agentBranchName / agentWorktreesRoot") {
    CHECK(app::sanitizeAgentName("fix bug") == "fix-bug");
    CHECK(app::sanitizeAgentName("feat/my:task?1*2") == "feat-my-task-1-2");
    CHECK(app::sanitizeAgentName("  ..leading..and..trailing..  ") == "leading-and-trailing");
    CHECK(app::sanitizeAgentName("foo.lock") == "foo");
    CHECK(app::sanitizeAgentName("///   ...") == "");

    CHECK(app::agentBranchName("fix-bug") == "agent/fix-bug");

    const fs::path root = fs::path(L"C:\\work\\myrepo");
    CHECK(app::agentWorktreesRoot(root) == fs::path(L"C:\\work\\myrepo.worktrees"));
}

TEST_CASE("allocateAgentNameAndWorktree: 重複回避 (-2, -3)") {
    TempDir tmp(L"alloc");
    const fs::path repo = tmp.path / L"sample";
    fs::create_directories(repo);
    const fs::path wtRoot = app::agentWorktreesRoot(repo);
    fs::create_directories(wtRoot / L"task-2");

    const auto [name1, path1] = app::allocateAgentNameAndWorktree(repo, "task", {}, {});
    CHECK(name1 == "task");
    CHECK(path1 == wtRoot / L"task");

    // "task" は既存タスク、"task-2" はディスク上、"agent/task-3" は既存ブランチ -> "task-4"
    const auto [name4, path4] =
        app::allocateAgentNameAndWorktree(repo, "task", {"task"}, {"main", "agent/task-3"});
    CHECK(name4 == "task-4");
    CHECK(path4 == wtRoot / L"task-4");
}

TEST_CASE("computeAgentStatus: 5 秒以上の無出力で入力待ち") {
    CHECK(app::computeAgentStatus(false, 1000, 10000) == app::AgentStatus::Exited);
    CHECK(app::computeAgentStatus(true, 1000, 5999) == app::AgentStatus::Running);
    CHECK(app::computeAgentStatus(true, 1000, 6000) == app::AgentStatus::WaitingInput);
    CHECK(app::computeAgentStatus(true, 1000, 9000) == app::AgentStatus::WaitingInput);
    CHECK(app::computeAgentStatus(true, 0, 9000) == app::AgentStatus::Running);
}

TEST_CASE("serializeAgentTasks / deserializeAgentTasks: JSON 保存と復元") {
    std::vector<app::AgentTask> tasks;
    app::AgentTask t;
    t.id = "agent-1-alpha";
    t.name = "alpha";
    t.branch = "agent/alpha";
    t.baseBranch = "main";
    t.worktree = fs::path(L"C:\\work\\repo.worktrees\\alpha");
    t.toolId = "claude";
    t.toolName = "Claude Code";
    t.toolCommand = "claude";
    t.terminalId = "terminal:2";
    t.status = app::AgentStatus::Running;
    tasks.push_back(t);

    const std::string dumped = json::dump(app::serializeAgentTasks(tasks));
    const auto restored = app::deserializeAgentTasks(json::parse(dumped));
    REQUIRE(restored.size() == 1);
    CHECK(restored[0].id == "agent-1-alpha");
    CHECK(restored[0].name == "alpha");
    CHECK(restored[0].branch == "agent/alpha");
    CHECK(restored[0].baseBranch == "main");
    CHECK(restored[0].worktree == t.worktree);
    CHECK(restored[0].toolId == "claude");
    CHECK(restored[0].toolName == "Claude Code");
    CHECK(restored[0].toolCommand == "claude");
    // 復元直後はターミナル未起動で Exited
    CHECK(restored[0].terminalId.empty());
    CHECK(restored[0].status == app::AgentStatus::Exited);
}

TEST_CASE("parseGitNumstat / parseGitStatusPorcelainV1Z / parseGitWorktreeListPorcelain / parseGitDiffNameStatusZ") {
    const auto stat = app::parseGitNumstat("10\t2\tsrc/a.cpp\n-\t-\tassets/logo.png\n3\t0\tREADME.md\n");
    CHECK(stat.files == 3);
    CHECK(stat.added == 13);
    CHECK(stat.deleted == 2);

    std::string statusRaw;
    statusRaw += " M src/main.cpp";
    statusRaw.push_back('\0');
    statusRaw += "R  src/new.cpp";
    statusRaw.push_back('\0');
    statusRaw += "src/old.cpp";
    statusRaw.push_back('\0');
    statusRaw += "?? notes.txt";
    statusRaw.push_back('\0');
    const auto entries = app::parseGitStatusPorcelainV1Z(statusRaw);
    REQUIRE(entries.size() == 3);
    CHECK(entries[0].index == ' ');
    CHECK(entries[0].work == 'M');
    CHECK(entries[0].path == "src/main.cpp");
    CHECK(entries[1].index == 'R');
    CHECK(entries[1].path == "src/new.cpp");
    CHECK(entries[1].origPath == "src/old.cpp");
    CHECK(entries[2].index == '?');
    CHECK(entries[2].work == '?');
    CHECK(entries[2].path == "notes.txt");

    const std::string wtRaw =
        "worktree C:/work/repo\n"
        "HEAD 1111111111111111111111111111111111111111\n"
        "branch refs/heads/main\n"
        "\n"
        "worktree C:/work/repo.worktrees/fix-1\n"
        "HEAD 2222222222222222222222222222222222222222\n"
        "branch refs/heads/agent/fix-1\n";
    const auto wts = app::parseGitWorktreeListPorcelain(wtRaw);
    REQUIRE(wts.size() == 2);
    CHECK(wts[0].branch == "main");
    CHECK(wts[1].branch == "agent/fix-1");

    std::string nsRaw;
    nsRaw += "M";
    nsRaw.push_back('\0');
    nsRaw += "a.cpp";
    nsRaw.push_back('\0');
    nsRaw += "R100";
    nsRaw.push_back('\0');
    nsRaw += "old.cpp";
    nsRaw.push_back('\0');
    nsRaw += "new.cpp";
    nsRaw.push_back('\0');
    nsRaw += "D";
    nsRaw.push_back('\0');
    nsRaw += "gone.cpp";
    nsRaw.push_back('\0');
    const auto files = app::parseGitDiffNameStatusZ(nsRaw);
    REQUIRE(files.size() == 3);
    CHECK(files[0].status == 'M');
    CHECK(files[0].path == "a.cpp");
    CHECK(files[1].status == 'R');
    CHECK(files[1].oldPath == "old.cpp");
    CHECK(files[1].path == "new.cpp");
    CHECK(files[2].status == 'D');
    CHECK(files[2].path == "gone.cpp");
}

TEST_CASE("一時リポジトリでの実 git 操作 (worktree 作成・差分・コミット・merge・ジャンクション保護付き削除)") {
    const core::Environment env = core::currentEnvironment();
    const fs::path gitExe = app::findGitExe(env);
    if (gitExe.empty()) {
        MESSAGE("git.exe が PATH にないため実操作テストをスキップ");
        return;
    }

    TempDir tmp(L"realgit");
    const fs::path repo = tmp.path / L"demo";
    fs::create_directories(repo);

    REQUIRE(app::runGitSync(gitExe, repo, {L"init", L"-b", L"main"}).ok());
    REQUIRE(app::runGitSync(gitExe, repo, {L"config", L"user.name", L"PrestoTest"}).ok());
    REQUIRE(app::runGitSync(gitExe, repo, {L"config", L"user.email", L"test@example.com"}).ok());
    REQUIRE(app::runGitSync(gitExe, repo, {L"config", L"core.autocrlf", L"false"}).ok());
    writeText(repo / L"hello.txt", "line1\nline2\n");
    writeText(repo / L"drop.txt", "to be removed\n");
    REQUIRE(app::gitCommitAll(gitExe, repo, "initial").ok());

    const auto info = app::queryGitRepoInfo(repo, env);
    REQUIRE(info.gitFound);
    REQUIRE(info.isRepo);
    CHECK(info.currentBranch == "main");

    // 1) worktree 作成
    const auto [name1, wt1] = app::allocateAgentNameAndWorktree(info.root, "feat one", {}, info.branches);
    CHECK(name1 == "feat-one");
    const std::string branch1 = app::agentBranchName(name1);
    REQUIRE(app::gitCreateWorktree(gitExe, info.root, branch1, wt1, "main").ok());
    REQUIRE(fs::exists(wt1 / L"hello.txt"));

    // 2) worktree で変更・追加・削除
    writeText(wt1 / L"hello.txt", "line1\nline2-edited\nline3\n");
    writeText(wt1 / L"added.txt", "brand new\n");
    fs::remove(wt1 / L"drop.txt");

    const auto summary = app::queryWorktreeSummary(gitExe, wt1, "main");
    CHECK(summary.ok);
    CHECK(summary.hasUncommitted);
    CHECK(summary.uncommittedFiles == 3);
    CHECK(summary.diff.files == 3);
    CHECK(summary.diff.added >= 3);
    CHECK(summary.diff.deleted >= 2);

    const auto changed = app::queryWorktreeChangedFiles(gitExe, wt1, "main");
    REQUIRE(changed.ok);
    CHECK(changed.files.size() == 3);
    CHECK(app::gitShowFileAtCommit(gitExe, wt1, changed.mergeBase, "hello.txt") == "line1\nline2\n");

    // 3) コミットして main に --no-ff で取り込む
    REQUIRE(app::gitCommitAll(gitExe, wt1, "feat-one changes").ok());
    const auto merge = app::gitMergeNoFf(gitExe, info.root, branch1);
    CHECK(merge.ok);
    CHECK(!merge.conflicted);
    CHECK(readText(info.root / L"hello.txt") == "line1\nline2-edited\nline3\n");
    CHECK(fs::exists(info.root / L"added.txt"));
    CHECK(!fs::exists(info.root / L"drop.txt"));

    // 4) worktree 内にジャンクションを置き、リンク先を消さずに worktree とブランチを破棄できること
    const fs::path targetDir = tmp.path / L"external-target";
    writeText(targetDir / L"keep.txt", "precious");
    const fs::path linkPath = wt1 / L"linked-tools";
    {
        wchar_t sys[MAX_PATH]{};
        GetSystemDirectoryW(sys, MAX_PATH);
        core::ProcessOptions po;
        po.exe = fs::path(sys) / L"cmd.exe";
        po.args = {L"/c", L"mklink", L"/J", linkPath.wstring(), targetDir.wstring()};
        std::mutex m;
        std::condition_variable cv;
        bool done = false;
        auto p = core::Process::start(
            po, nullptr, nullptr,
            [&](int) {
                std::lock_guard lock(m);
                done = true;
                cv.notify_all();
            });
        REQUIRE(p != nullptr);
        std::unique_lock lock(m);
        cv.wait_for(lock, std::chrono::seconds(10), [&] { return done; });
    }
    REQUIRE(fs::exists(linkPath / L"keep.txt"));

    const auto discard = app::gitRemoveWorktreeAndBranch(gitExe, info.root, wt1, branch1);
    CHECK(discard.ok);
    CHECK(discard.removedLinks == 1);
    CHECK(!fs::exists(wt1));
    // リンク先の実体は無傷
    CHECK(readText(targetDir / L"keep.txt") == "precious");
}

TEST_CASE("defaultForkAgentName / buildAgentTaskTree / parent serialization") {
    TempDir tmp(L"fork_meta");
    const fs::path repo = tmp.path / L"repo";
    fs::create_directories(repo);

    CHECK(app::defaultForkAgentName(repo, "task-a", {}, {}) == "task-a-fork-1");
    CHECK(app::defaultForkAgentName(repo, "task-a", {"task-a-fork-1"}, {"agent/task-a-fork-2"}) ==
          "task-a-fork-3");

    std::vector<app::AgentTask> tasks;
    app::AgentTask a;
    a.id = "1";
    a.name = "root-a";
    a.branch = "agent/root-a";
    a.worktree = repo / L"a";
    tasks.push_back(a);

    app::AgentTask b;
    b.id = "2";
    b.name = "root-b";
    b.branch = "agent/root-b";
    b.worktree = repo / L"b";
    tasks.push_back(b);

    app::AgentTask a1;
    a1.id = "3";
    a1.name = "child-a1";
    a1.branch = "agent/child-a1";
    a1.worktree = repo / L"a1";
    a1.parentName = "root-a";
    a1.forkedPrompt = "BANANA を覚えて";
    a1.sessionId = "sid-123";
    tasks.push_back(a1);

    app::AgentTask a1_1;
    a1_1.id = "4";
    a1_1.name = "grand-a1";
    a1_1.branch = "agent/grand-a1";
    a1_1.worktree = repo / L"a1_1";
    a1_1.parentName = "child-a1";
    tasks.push_back(a1_1);

    const auto tree = app::buildAgentTaskTree(tasks);
    REQUIRE(tree.size() == 4);
    CHECK(tasks[tree[0].index].name == "root-a");
    CHECK(tree[0].depth == 0);
    CHECK(tasks[tree[1].index].name == "child-a1");
    CHECK(tree[1].depth == 1);
    CHECK(tasks[tree[2].index].name == "grand-a1");
    CHECK(tree[2].depth == 2);
    CHECK(tasks[tree[3].index].name == "root-b");
    CHECK(tree[3].depth == 0);

    const auto restored = app::deserializeAgentTasks(json::parse(json::dump(app::serializeAgentTasks(tasks))));
    REQUIRE(restored.size() == 4);
    CHECK(restored[2].parentName == "root-a");
    CHECK(restored[2].forkedPrompt == "BANANA を覚えて");
    CHECK(restored[2].sessionId == "sid-123");
}

TEST_CASE("gitCreateWorktreeFromCurrentState: 未コミット変更も含めて写し元 worktree は変えない") {
    const core::Environment env = core::currentEnvironment();
    const fs::path gitExe = app::findGitExe(env);
    if (gitExe.empty()) {
        MESSAGE("git.exe not found; skipping");
        return;
    }

    TempDir tmp(L"fork_wt");
    const fs::path repo = tmp.path / L"repo";
    fs::create_directories(repo);
    REQUIRE(app::runGitSync(gitExe, repo, {L"init", L"-b", L"main"}).ok());
    REQUIRE(app::runGitSync(gitExe, repo, {L"config", L"user.name", L"PrestoTest"}).ok());
    REQUIRE(app::runGitSync(gitExe, repo, {L"config", L"user.email", L"test@example.com"}).ok());
    writeText(repo / L"hello.txt", "original\n");
    REQUIRE(app::gitCommitAll(gitExe, repo, "initial").ok());

    const fs::path wt1 = app::agentWorktreesRoot(repo) / L"parent";
    REQUIRE(app::gitCreateWorktree(gitExe, repo, "agent/parent", wt1, "main").ok());
    // 元の worktree に未コミットの変更を作る
    writeText(wt1 / L"hello.txt", "uncommitted-in-parent\n");

    const fs::path wt2 = app::agentWorktreesRoot(repo) / L"child";
    const auto res = app::gitCreateWorktreeFromCurrentState(gitExe, repo, wt1, "agent/child", wt2);
    REQUIRE(res.ok());
    // 新しい worktree に未コミット変更の内容が写っている (core.autocrlf による CRLF 変換を許容)
    CHECK(readText(wt2 / L"hello.txt").find("uncommitted-in-parent") != std::string::npos);
    // 元の worktree もそのまま残っている
    CHECK(readText(wt1 / L"hello.txt") == "uncommitted-in-parent\n");
    const auto st = app::queryWorktreeSummary(gitExe, wt1, "main");
    CHECK(st.hasUncommitted);
}

TEST_CASE("保存されたタスクの復元: 端末に打ち込むコマンド、git の引数、会話 ID を確かめる") {
    const auto task = [](const char* command, const char* branch, const char* base, const char* session,
                         const char* worktree = "C:\\wt\\a", const char* tool = "claude") {
        return json::Value::makeObject()
            .set("id", "1")
            .set("name", "a")
            .set("branch", branch)
            .set("baseBranch", base)
            .set("worktree", worktree)
            .set("toolId", tool)
            .set("toolCommand", command)
            .set("sessionId", session);
    };
    const auto one = [](json::Value v) {
        auto arr = json::Value::makeArray();
        arr.push(std::move(v));
        return app::deserializeAgentTasks(arr);
    };
    auto r = one(task("claude --resume abc-123", "agent/a", "main", "abc-123"));
    REQUIRE(r.size() == 1);
    CHECK(r[0].toolCommand == "claude --resume abc-123");
    CHECK(r[0].sessionId == "abc-123");

    for (const char* bad : {"calc", "claude; calc", "claude --resume x; calc", "claude --resume -x", "claude\ncalc",
                            "claude --resume $(calc)"}) {
        r = one(task(bad, "agent/a", "main", ""));
        REQUIRE(r.size() == 1);
        CHECK_MESSAGE(r[0].toolCommand == "claude", bad);
    }
    r = one(task("calc", "agent/a", "main", "x y", "C:\\wt\\a", "shell"));
    REQUIRE(r.size() == 1);
    CHECK(r[0].toolCommand.empty());
    CHECK(r[0].sessionId.empty());

    CHECK(one(task("claude", "--force", "main", "")).empty());
    CHECK(one(task("claude", "agent/a", "main", "", "relative\\dir")).empty());
    r = one(task("claude", "agent/a", "--upload-pack=calc", ""));
    REQUIRE(r.size() == 1);
    CHECK(r[0].baseBranch.empty());
}
