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
#else
TEST_CASE("未実装") { FAIL("app/git_core.cpp がない"); }
#endif
