// U7: git status の解析 (ウィンドウなし)
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"
#if __has_include("app/git_core.cpp")
#include "app/git_core.cpp"

using namespace std::string_literals;

TEST_CASE("status") {
    const std::string h = "100644 100644 100644 1111111111111111111111111111111111111111 2222222222222222222222222222222222222222 ";
    const auto s = app::parseStatus(
        "# branch.oid 1111\0# branch.head main\0# branch.upstream origin/main\0# branch.ab +2 -1\0"s +
        "1 .M N... " + h + "src/日本 語.cpp\0"s + "1 A. N... " + h + "new.cpp\0"s +
        "2 R. N... " + h + "R100 b c.txt\0old name.txt\0"s +
        "u UU N... 100644 100644 100644 100644 1111111111111111111111111111111111111111 2222222222222222222222222222222222222222 "
        "3333333333333333333333333333333333333333 x.cpp\0"s +
        "? un tracked.txt\0! ignored\0"s);
    CHECK(s.branch == "main");
    CHECK(s.upstream == "origin/main");
    CHECK_FALSE(s.unborn);
    CHECK(s.hasAb);
    CHECK(s.ahead == 2);
    CHECK(s.behind == 1);
    REQUIRE(s.entries.size() == 5);
    CHECK(s.entries[0].path == "src/日本 語.cpp");
    CHECK(s.entries[0].index == '.');
    CHECK(s.entries[0].work == 'M');
    CHECK(s.entries[1].index == 'A');
    CHECK(s.entries[2].path == "b c.txt");
    CHECK(s.entries[2].oldPath == "old name.txt");
    CHECK(s.entries[3].conflicted);
    CHECK(s.entries[3].path == "x.cpp");
    CHECK(s.entries[4].path == "un tracked.txt");
    CHECK(s.entries[4].work == '?');
    CHECK(app::parseStatus("").entries.empty());
    CHECK(app::parseStatus("1 .M").entries.empty());  // 途中で切れていても落ちない
    CHECK(app::parseStatus("2 R. N... " + h + "R100 a").entries.size() <= 1);
}

TEST_CASE("log") {
    const std::string sep = "\x1f";
    const std::string out =
        "aaaa1111" + sep + "bbbb2222 cccc3333" + sep +
        "HEAD -> refs/heads/main, refs/heads/dev, refs/remotes/origin/main, refs/remotes/origin/HEAD -> refs/remotes/origin/main, tag: refs/tags/v1.0" +
        sep + "山田 太郎" + sep + "1700000000" + sep + "マージ: 機能追加" + "\0"s +
        "bbbb2222" + sep + "dddd4444" + sep + "HEAD" + sep + "alice" + sep + "1699999000" + sep + "detached" + "\0"s +
        "dddd4444" + sep + "" + sep + "" + sep + "bob" + sep + "1699998000" + sep + "最初のコミット";  // 末尾に NUL がなくても読める

    const auto list = app::parseLog(out);
    REQUIRE(list.size() == 3);

    CHECK(list[0].hash == "aaaa1111");
    CHECK(list[0].parents == std::vector<std::string>{"bbbb2222", "cccc3333"});
    CHECK(list[0].head);
    REQUIRE(list[0].refs.size() == 4);
    CHECK(list[0].refs[0].kind == app::GitRef::Kind::Head);
    CHECK(list[0].refs[0].name == "main");
    CHECK(list[0].refs[1].kind == app::GitRef::Kind::Local);
    CHECK(list[0].refs[1].name == "dev");
    CHECK(list[0].refs[2].kind == app::GitRef::Kind::Remote);
    CHECK(list[0].refs[2].name == "origin/main");
    CHECK(list[0].refs[3].kind == app::GitRef::Kind::Tag);
    CHECK(list[0].refs[3].name == "v1.0");
    CHECK(list[0].author == "山田 太郎");
    CHECK(list[0].time == 1700000000);
    CHECK(list[0].subject == "マージ: 機能追加");

    CHECK(list[1].hash == "bbbb2222");
    CHECK(list[1].parents == std::vector<std::string>{"dddd4444"});
    CHECK(list[1].head);
    REQUIRE(list[1].refs.size() == 1);
    CHECK(list[1].refs[0].kind == app::GitRef::Kind::Head);
    CHECK(list[1].refs[0].name == "HEAD");

    CHECK(list[2].hash == "dddd4444");
    CHECK(list[2].parents.empty());
    CHECK_FALSE(list[2].head);
    CHECK(list[2].refs.empty());
    CHECK(list[2].subject == "最初のコミット");

    CHECK(app::parseLog("").empty());
    CHECK(app::parseLog("broken\x1fonly_two").empty());
    CHECK(app::parseLog("\x1f\x1f\x1f\x1f\x1f" "empty_hash").empty());
}

TEST_CASE("status_upstream_cases") {
    const auto unborn = app::parseStatus("# branch.oid (initial)\0# branch.head main\0"s);
    CHECK(unborn.branch == "main");
    CHECK(unborn.unborn);
    CHECK(unborn.upstream.empty());
    CHECK_FALSE(unborn.hasAb);

    // 追跡先の設定はあるが、リモートの枝が消えている (branch.ab が出ない)
    const auto gone = app::parseStatus("# branch.oid 1111\0# branch.head main\0# branch.upstream origin/main\0"s);
    CHECK(gone.branch == "main");
    CHECK_FALSE(gone.unborn);
    CHECK(gone.upstream == "origin/main");
    CHECK_FALSE(gone.hasAb);

    const auto detached = app::parseStatus("# branch.oid 1111\0# branch.head (detached)\0"s);
    CHECK(detached.branch == "(detached)");
    CHECK(detached.upstream.empty());
    CHECK_FALSE(detached.hasAb);

    const auto noUpstream = app::parseStatus("# branch.oid 1111\0# branch.head feat\0"s);
    CHECK(noUpstream.branch == "feat");
    CHECK(noUpstream.upstream.empty());
    CHECK_FALSE(noUpstream.hasAb);
}

TEST_CASE("push_rejected") {
    CHECK(app::isPushRejected(" ! [rejected]        main -> main (fetch first)\nerror: failed to push some refs"));
    CHECK(app::isPushRejected(" ! [rejected]        main -> main (non-fast-forward)\nhint: Updates were rejected because the tip of your current branch is behind"));
    CHECK(app::isPushRejected("hint: Updates were rejected because the remote contains work that you do not have locally."));
    CHECK_FALSE(app::isPushRejected("fatal: Could not read from remote repository."));
    CHECK_FALSE(app::isPushRejected("Everything up-to-date"));
    CHECK_FALSE(app::isPushRejected(""));
}

TEST_CASE("branches") {
    const auto b = app::parseBranches("*\x1fmain\x1forigin/main\n \x1f" "feature/x\x1f\n \x1fフィーチャ\x1f\n"s);
    REQUIRE(b.size() == 3);
    CHECK(b[0].name == "main");
    CHECK(b[0].current);
    CHECK(b[0].upstream == "origin/main");
    CHECK(b[1].name == "feature/x");
    CHECK_FALSE(b[1].current);
    CHECK(b[1].upstream.empty());
    CHECK(b[2].name == "フィーチャ");
    // 切り離し中の行や壊れた行は飛ばす
    const auto d = app::parseBranches("*\x1f(HEAD detached at abc1234)\x1f\n \x1fmain\x1f\r\nbroken line\n\n"s);
    REQUIRE(d.size() == 1);
    CHECK(d[0].name == "main");
    CHECK(app::parseBranches("").empty());
}

TEST_CASE("branch_name") {
    for (const char* ok : {"main", "feature/x", "fix-123", "release_1.0", "a.b", "日本語", "x@y", "a/b/c", "v1.2.3-rc1"})
        CHECK_MESSAGE(app::isValidBranchName(ok), ok);
    for (const char* bad : {"", "@", "-x", "--force", "/x", "x/", "x.", "a..b", "a//b", "a@{b", "a b", "a~b", "a^b", "a:b", "a?b", "a*b", "a[b",
                            "a\\b", ".hidden", "a/.b", "x.lock", "a.lock/b", "a\tb", "a\x7f"})
        CHECK_MESSAGE(!app::isValidBranchName(bad), bad);
    CHECK_FALSE(app::isValidBranchName("a\nb"));
}

TEST_CASE("remote_branch_local_name") {
    CHECK(app::remoteBranchLocalName("origin/main") == "main");
    CHECK(app::remoteBranchLocalName("origin/feature/x") == "feature/x");
    CHECK(app::remoteBranchLocalName("upstream/release/v1.0") == "release/v1.0");
    CHECK(app::remoteBranchLocalName("main").empty());
    CHECK(app::remoteBranchLocalName("").empty());
    CHECK(app::remoteBranchLocalName("/main").empty());
    CHECK(app::remoteBranchLocalName("origin/").empty());
    CHECK(app::remoteBranchLocalName("origin/-bad").empty());
    CHECK(app::remoteBranchLocalName("origin/a..b").empty());
}

TEST_CASE("branch_not_merged") {
    CHECK(app::isBranchNotMerged("error: the branch 'feat' is not fully merged.\nIf you are sure you want to delete it, run 'git branch -D feat'."));
    CHECK(app::isBranchNotMerged("error: The branch 'feat' is not fully merged."));
    CHECK(app::isBranchNotMerged("not fully merged"));
    CHECK_FALSE(app::isBranchNotMerged("error: branch 'feat' not found."));
    CHECK_FALSE(app::isBranchNotMerged("error: cannot delete branch 'main' used by worktree"));
    CHECK_FALSE(app::isBranchNotMerged(""));
}

TEST_CASE("valid_commit_hash") {
    CHECK(app::isValidCommitHash("abcd"));
    CHECK(app::isValidCommitHash("0123456789abcdefABCDEF"));
    CHECK(app::isValidCommitHash(std::string(40, 'a')));
    CHECK(app::isValidCommitHash(std::string(64, 'F')));
    CHECK_FALSE(app::isValidCommitHash(""));
    CHECK_FALSE(app::isValidCommitHash("abc"));
    CHECK_FALSE(app::isValidCommitHash(std::string(65, 'a')));
    CHECK_FALSE(app::isValidCommitHash("abcdg"));
    CHECK_FALSE(app::isValidCommitHash("-abcd"));
    CHECK_FALSE(app::isValidCommitHash("abc def"));
}

// gh を動かさない純粋な部分だけ。GitHub には触れない
TEST_CASE("repo_name") {
    for (const char* ok : {"a", "my-repo", "My_Repo.2", "x.y", "...a", "a.gita"})
        CHECK_MESSAGE(app::isValidRepoName(ok), ok);
    for (const char* bad : {"", ".", "..", "a b", "a/b", "日本語", "x.git", "a:b", "a\\b"})
        CHECK_MESSAGE(!app::isValidRepoName(bad), bad);
    CHECK_FALSE(app::isValidRepoName(std::string(101, 'a')));
    CHECK(app::isValidRepoName(std::string(100, 'a')));
}

TEST_CASE("repo_default_name") {
    CHECK(app::defaultRepoName("PrestoIDE") == "PrestoIDE");
    CHECK(app::defaultRepoName("my project") == "my-project");
    CHECK(app::defaultRepoName("a  b (1)") == "a-b-1");
    CHECK(app::defaultRepoName("日本語").empty());
    CHECK(app::defaultRepoName("").empty());
    CHECK(app::defaultRepoName("x.git").empty());
}

TEST_CASE("gh_create_args") {
    const auto a = app::ghCreateArgs({"demo", "", true});
    const std::vector<std::string> expect = {"repo", "create", "demo", "--private", "--source", ".", "--remote", "origin"};
    CHECK(a == expect);
    const auto b = app::ghCreateArgs({"demo", "My tool", false});
    REQUIRE(b.size() == 10);
    CHECK(b[3] == "--public");
    CHECK(b[8] == "--description");
    CHECK(b[9] == "My tool");
}

TEST_CASE("gh_auth_status") {
    const auto ok = app::parseGhAuthStatus(0, "github.com\n  \xE2\x9C\x93 Logged in to github.com account octocat (keyring)\n  - Active account: true\n");
    CHECK(ok.loggedIn);
    CHECK(ok.account == "octocat");
    const auto no = app::parseGhAuthStatus(1, "You are not logged into any GitHub hosts. To log in, run: gh auth login\n");
    CHECK_FALSE(no.loggedIn);
    CHECK(no.account.empty());
    CHECK(app::parseGhAuthStatus(0, "").loggedIn);
    CHECK_FALSE(app::parseGhAuthStatus(4, "Logged in to github.com account x").loggedIn);
}

TEST_CASE("gh_failure") {
    using F = app::GhFailure;
    CHECK(app::classifyGhCreateFailure("GraphQL: Name already exists on this account (createRepository)") == F::NameTaken);
    CHECK(app::classifyGhCreateFailure("To get started with GitHub CLI, please run:  gh auth login") == F::NotLoggedIn);
    CHECK(app::classifyGhCreateFailure("HTTP 401: Bad credentials") == F::NotLoggedIn);
    CHECK(app::classifyGhCreateFailure("network unreachable") == F::Other);
    CHECK(app::classifyGhCreateFailure("") == F::Other);
}

TEST_CASE("remote_plan") {
    using S = app::RemoteStep;
    using V = std::vector<S>;
    CHECK(app::planRemote(false, false, false).steps == V{S::Init, S::Create});
    CHECK(app::planRemote(true, false, false).steps == V{S::Create});
    CHECK(app::planRemote(true, false, true).steps == V{S::Create, S::Push});
    // origin があれば何もしない (上書きしない)
    for (const bool commits : {false, true}) {
        const auto p = app::planRemote(true, true, commits);
        CHECK(p.originExists);
        CHECK(p.steps.empty());
    }
}
TEST_CASE("sync_failure") {
    using F = app::SyncFailure;
    CHECK(app::classifySyncFailure("fatal: Not possible to fast-forward, aborting.") == F::Diverged);
    CHECK(app::classifySyncFailure("hint: Diverging branches can't be fast-forwarded, you need to either:") == F::Diverged);
    CHECK(app::classifySyncFailure("error: Your local changes to the following files would be overwritten by merge:\n\ta.txt\nPlease commit your changes or stash them before you merge.") == F::WouldOverwrite);
    CHECK(app::classifySyncFailure("error: The following untracked working tree files would be overwritten by merge:") == F::WouldOverwrite);
    CHECK(app::classifySyncFailure("There is no tracking information for the current branch.\nPlease specify which branch you want to merge with.") == F::NoUpstream);
    CHECK(app::classifySyncFailure("fatal: No remote repository specified.  Please, specify either a URL or a\nremote name from which new revisions should be fetched.") == F::NoRemote);
    CHECK(app::classifySyncFailure("fatal: could not read Username for 'https://example.invalid': terminal prompts disabled") == F::Auth);
    CHECK(app::classifySyncFailure("git@example.invalid: Permission denied (publickey).\nfatal: Could not read from remote repository.") == F::Auth);
    CHECK(app::classifySyncFailure("fatal: unable to access 'https://example.invalid/': Could not resolve host: example.invalid") == F::Network);
    CHECK(app::classifySyncFailure("something else") == F::Other);
    CHECK(app::classifySyncFailure("") == F::Other);
}

TEST_CASE("sync_buttons") {
    using I = app::SyncInputs;
    const auto b = [](I in) { return app::syncButtons(in); };
    // リモートなし: どちらも押せない
    CHECK_FALSE(b({false, false, false, false}).fetch);
    CHECK_FALSE(b({false, false, false, false}).pull);
    // リモートあり・追跡先なし: フェッチだけ
    CHECK(b({true, false, false, false}).fetch);
    CHECK_FALSE(b({true, false, false, false}).pull);
    // 追跡先あり: どちらも
    CHECK(b({true, true, false, false}).fetch);
    CHECK(b({true, true, false, false}).pull);
    // 切り離し: フェッチだけ
    CHECK(b({true, true, true, false}).fetch);
    CHECK_FALSE(b({true, true, true, false}).pull);
    // 別の操作が動いている間は、どちらも押せない
    CHECK_FALSE(b({true, true, false, true}).fetch);
    CHECK_FALSE(b({true, true, false, true}).pull);
}

TEST_CASE("discard_path") {
    CHECK(app::isSafeRepoPath("a.txt"));
    CHECK(app::isSafeRepoPath("src/日本 語.cpp"));
    CHECK(app::isSafeRepoPath("dir/.gitignore"));
    CHECK(app::isSafeRepoPath("a[1]*.txt"));  // パターンの文字は、リテラルとして渡す
    CHECK_FALSE(app::isSafeRepoPath(""));
    CHECK_FALSE(app::isSafeRepoPath("/etc/passwd"));
    CHECK_FALSE(app::isSafeRepoPath("C:/x.txt"));
    CHECK_FALSE(app::isSafeRepoPath("..\\x.txt"));
    CHECK_FALSE(app::isSafeRepoPath("../x.txt"));
    CHECK_FALSE(app::isSafeRepoPath("a/../../x.txt"));
    CHECK_FALSE(app::isSafeRepoPath("a/./b"));
    CHECK_FALSE(app::isSafeRepoPath("a//b"));
    CHECK_FALSE(app::isSafeRepoPath("dir/"));
    CHECK_FALSE(app::isSafeRepoPath(".git/config"));
    CHECK_FALSE(app::isSafeRepoPath("sub/.GIT/hooks/x"));
}

TEST_CASE("discard_plan") {
    using K = app::DiscardKind;
    const auto plan = [](char index, char work, std::string path = "a.txt", std::string old = {}, bool conflicted = false) {
        app::GitEntry e;
        e.path = std::move(path);
        e.oldPath = std::move(old);
        e.index = index;
        e.work = work;
        e.conflicted = conflicted;
        return app::planDiscard(e);
    };
    // 変更・削除・ステージ済み (+ 編集) は HEAD に戻す
    for (const auto [i, w] : {std::pair{'.', 'M'}, {'.', 'D'}, {'M', '.'}, {'M', 'M'}, {'D', '.'}, {'T', '.'}}) {
        const auto p = plan(i, w);
        CHECK(p.kind == K::Restore);
        CHECK(p.paths == std::vector<std::string>{"a.txt"});
        CHECK_FALSE(p.deletes());
    }
    // 新しく追加したファイルは消える
    CHECK(plan('A', '.').kind == K::RemoveNew);
    CHECK(plan('A', 'M').kind == K::RemoveNew);
    CHECK(plan('.', 'A').kind == K::RemoveNew);
    CHECK(plan('A', '.').deletes());
    // 未追跡は消える
    CHECK(plan('?', '?').kind == K::Delete);
    CHECK(plan('?', '?').deletes());
    // 名前の変更は、元の名前を戻して新しい名前を消す
    const auto r = plan('R', '.', "new.txt", "old.txt");
    CHECK(r.kind == K::Rename);
    CHECK(r.paths == std::vector<std::string>{"old.txt", "new.txt"});
    CHECK(plan('R', '.', "new.txt", "../old.txt").kind == K::UnsafePath);
    // 断るもの
    CHECK(plan('U', 'U', "a.txt", {}, true).kind == K::Conflicted);
    CHECK(plan('.', 'M', "a.txt", {}, true).refused());
    CHECK(plan('?', '?', "nested/").kind == K::Directory);
    CHECK(plan('.', 'M', "../a.txt").kind == K::UnsafePath);
    CHECK(plan('?', '?', ".git/x").kind == K::UnsafePath);
    CHECK(plan('.', 'M', "").refused());
}

TEST_CASE("discard_args") {
    using V = std::vector<std::string>;
    const auto args = [](char index, char work, std::string path, std::string old = {}) {
        app::GitEntry e;
        e.path = std::move(path);
        e.oldPath = std::move(old);
        e.index = index;
        e.work = work;
        return app::discardArgs(app::planDiscard(e));
    };
    CHECK(args('.', 'M', "a b.txt") == V{"--literal-pathspecs", "restore", "--source=HEAD", "--staged", "--worktree", "--", "a b.txt"});
    CHECK(args('M', 'M', "x/y.cpp") == V{"--literal-pathspecs", "restore", "--source=HEAD", "--staged", "--worktree", "--", "x/y.cpp"});
    CHECK(args('A', '.', "n.txt") == V{"--literal-pathspecs", "restore", "--source=HEAD", "--staged", "--worktree", "--", "n.txt"});
    CHECK(args('R', '.', "new.txt", "old.txt") ==
          V{"--literal-pathspecs", "restore", "--source=HEAD", "--staged", "--worktree", "--", "old.txt", "new.txt"});
    // 未追跡は、そのパス 1 つだけの git clean -f (-d -x -f の重ね掛けはしない)
    CHECK(args('?', '?', "u.txt") == V{"--literal-pathspecs", "clean", "-f", "--", "u.txt"});
    // 断る計画からは、何も作らない
    CHECK(args('?', '?', "dir/").empty());
    CHECK(args('.', 'M', "../a.txt").empty());
    // どの引数列にも、パスなしの全体操作は出ない
    for (const V& a : {args('.', 'M', "a"), args('?', '?', "a"), args('R', '.', "b", "a")}) {
        CHECK(std::ranges::find(a, "--") != a.end());
        CHECK(std::ranges::find(a, "--hard") == a.end());
        CHECK(std::ranges::find(a, "-d") == a.end());
        CHECK(std::ranges::find(a, "-x") == a.end());
        CHECK(a.back() != "--");
    }
}

#else
TEST_CASE("未実装") { FAIL("app/git_core.cpp がない"); }
#endif

TEST_CASE("amend_plan") {
    using D = app::AmendDecision;
    const auto plan = [](bool hasCommit, bool isMerge, bool pushed) { return app::planAmend({hasCommit, isMerge, pushed}); };
    CHECK(plan(true, false, false) == D::Ok);
    // push 済みは確認が要る (force push が必要になる)
    CHECK(plan(true, false, true) == D::Pushed);
    // コミットがなければ断る。ほかの値には左右されない
    CHECK(plan(false, false, false) == D::NoCommit);
    CHECK(plan(false, true, true) == D::NoCommit);
    // マージコミットは push 済みかどうかに関わらず断る
    CHECK(plan(true, true, false) == D::Merge);
    CHECK(plan(true, true, true) == D::Merge);
}

TEST_CASE("stash_list") {
    const auto l = app::parseStashList("stash@{0}\x1f""1700000100\x1f""On main: 作業中 メモ\nstash@{1}\x1f""1700000000\x1f""WIP on main: abc1234 first\n"
                                       "stash@{x}\x1f""1\x1f""bad\nstash@{2}\x1f""not-a-time\x1f""odd time\nrandom line\n");
    REQUIRE(l.size() == 3);
    CHECK(l[0].index == 0);
    CHECK(l[0].time == 1700000100);
    CHECK(l[0].message == "On main: 作業中 メモ");
    CHECK(l[1].index == 1);
    CHECK(l[1].message == "WIP on main: abc1234 first");
    CHECK(l[2].index == 2);
    CHECK(l[2].time == 0);
    CHECK(app::parseStashList("").empty());
    CHECK(app::parseStashList("stash@{-1}\x1f""1\x1f""neg\nstash@{}\x1f""1\x1f""empty\n").empty());
}

TEST_CASE("stash_index") {
    const auto l = app::parseStashList("stash@{0}\x1f""1\x1f""a\nstash@{1}\x1f""2\x1f""b\n");
    CHECK(app::isStashIndexInList(l, 0));
    CHECK(app::isStashIndexInList(l, 1));
    CHECK_FALSE(app::isStashIndexInList(l, 2));
    CHECK_FALSE(app::isStashIndexInList(l, -1));
    CHECK_FALSE(app::isStashIndexInList({}, 0));
    CHECK(app::stashRef(7) == "stash@{7}");
    using Op = app::StashOp;
    CHECK(app::stashArgs(Op::Apply, l, 1) == std::vector<std::string>{"stash", "apply", "stash@{1}"});
    CHECK(app::stashArgs(Op::Pop, l, 0) == std::vector<std::string>{"stash", "pop", "stash@{0}"});
    CHECK(app::stashArgs(Op::Drop, l, 1) == std::vector<std::string>{"stash", "drop", "stash@{1}"});
    // 一覧にない番号は、何も渡さない
    CHECK(app::stashArgs(Op::Drop, l, 5).empty());
    CHECK(app::stashArgs(Op::Pop, l, -1).empty());
}

TEST_CASE("stash_push_args") {
    CHECK(app::stashPushArgs("") == std::vector<std::string>{"stash", "push", "-u"});
    CHECK(app::stashPushArgs("  \n") == std::vector<std::string>{"stash", "push", "-u"});
    CHECK(app::stashPushArgs("--force x") == std::vector<std::string>{"stash", "push", "-u", "-m", "--force x"});
}

TEST_CASE("stash_age") {
    CHECK(app::stashAge(100, 100).n == 0);
    CHECK(app::stashAge(100, 200).n == 0);
    CHECK(app::stashAge(3000, 0).n == 50);
    CHECK(app::stashAge(3000, 0).unit == 'm');
    CHECK(app::stashAge(7300, 0).n == 2);
    CHECK(app::stashAge(7300, 0).unit == 'h');
    CHECK(app::stashAge(86400 * 3 + 5, 0).n == 3);
    CHECK(app::stashAge(86400 * 3 + 5, 0).unit == 'd');
}
