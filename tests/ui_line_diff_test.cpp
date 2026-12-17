// 行単位の差分 (line_diff) の単体テスト
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"
#if __has_include("editor/line_diff.cpp")
#include "editor/line_diff.cpp"

using editor::ChangeKind;
using editor::LineChange;
using editor::diffLines;

TEST_CASE("同じ内容・改行コードの違いは無視") {
    CHECK(diffLines("", "").empty());
    CHECK(diffLines("a\nb\nc\n", "a\nb\nc\n").empty());
    CHECK(diffLines("a\r\nb\r\nc\r\n", "a\nb\nc\n").empty());
    CHECK(diffLines("a\nb", "a\r\nb\r\n").empty());
}

TEST_CASE("追加・変更・削除の基本") {
    // 追加
    {
        const auto r = diffLines("a\nc\n", "a\nb1\nb2\nc\n");
        REQUIRE(r.size() == 1);
        CHECK(r[0] == LineChange{1, 2, ChangeKind::Added});
    }
    // 削除
    {
        const auto r = diffLines("a\nb1\nb2\nc\n", "a\nc\n");
        REQUIRE(r.size() == 1);
        CHECK(r[0] == LineChange{1, 1, ChangeKind::Deleted});
    }
    // 変更 (同じ行数)
    {
        const auto r = diffLines("a\nb\nc\n", "a\nB\nc\n");
        REQUIRE(r.size() == 1);
        CHECK(r[0] == LineChange{1, 1, ChangeKind::Modified});
    }
    // 変更 + 追加 (置換後の方が長い)
    {
        const auto r = diffLines("a\nb\nc\n", "a\nB\nD\nc\n");
        REQUIRE(r.size() == 2);
        CHECK(r[0] == LineChange{1, 1, ChangeKind::Modified});
        CHECK(r[1] == LineChange{2, 1, ChangeKind::Added});
    }
    // 空からの追加・全削除
    {
        const auto r = diffLines("", "x\ny\n");
        REQUIRE(r.size() == 1);
        CHECK(r[0] == LineChange{0, 2, ChangeKind::Added});
    }
    {
        const auto r = diffLines("x\ny\n", "");
        REQUIRE(r.size() == 1);
        CHECK(r[0] == LineChange{0, 1, ChangeKind::Deleted});
    }
}

TEST_CASE("複数箇所の変更") {
    const auto r = diffLines("1\n2\n3\n4\n5\n6\n", "1\nTWO\n3\n4\n4.5\n5\n");
    REQUIRE(r.size() == 3);
    CHECK(r[0] == LineChange{1, 1, ChangeKind::Modified});
    CHECK(r[1] == LineChange{4, 1, ChangeKind::Added});
    CHECK(r[2] == LineChange{6, 1, ChangeKind::Deleted});
}

TEST_CASE("大きすぎる差分は 1 つにまとめる") {
    std::string a, b;
    for (int i = 0; i < 1500; ++i) {
        a += "old_" + std::to_string(i) + "\n";
        b += "new_" + std::to_string(i) + "\n";
    }
    const auto r = diffLines(a, b);
    REQUIRE(r.size() == 1);
    CHECK(r[0] == LineChange{0, 1500, ChangeKind::Modified});
}
TEST_CASE("ガターの印: 行ごとの種類に直す") {
    using editor::gutterMarks;
    CHECK(gutterMarks({}, 0).empty());
    CHECK(gutterMarks({{0, 1, ChangeKind::Added}}, -1).empty());
    {
        const auto m = gutterMarks({}, 3);
        REQUIRE(m.size() == 3);
        for (const auto& e : m) CHECK_FALSE(e.has_value());
    }
    {
        const auto m = gutterMarks({{1, 2, ChangeKind::Added}, {4, 1, ChangeKind::Modified}, {5, 1, ChangeKind::Deleted}}, 6);
        REQUIRE(m.size() == 6);
        CHECK_FALSE(m[0].has_value());
        CHECK(m[1] == ChangeKind::Added);
        CHECK(m[2] == ChangeKind::Added);
        CHECK_FALSE(m[3].has_value());
        CHECK(m[4] == ChangeKind::Modified);
        CHECK(m[5] == ChangeKind::Deleted);
    }
    // 範囲外は切り詰める。Deleted は最終行に付く。Added / Modified は Deleted より優先
    {
        const auto m = gutterMarks({{1, 10, ChangeKind::Modified}, {9, 1, ChangeKind::Deleted}, {2, 1, ChangeKind::Deleted}}, 3);
        REQUIRE(m.size() == 3);
        CHECK(m[1] == ChangeKind::Modified);
        CHECK(m[2] == ChangeKind::Modified);
    }
    // diffLines の結果をそのまま渡せる
    {
        const auto m = gutterMarks(diffLines("1\n2\n3\n4\n5\n6\n", "1\nTWO\n3\n4\n4.5\n5\n"), 6);
        REQUIRE(m.size() == 6);
        CHECK(m[1] == ChangeKind::Modified);
        CHECK(m[4] == ChangeKind::Added);
        CHECK(m[5].has_value());
    }
}
#else
TEST_CASE("未実装") { FAIL("editor/line_diff.cpp がない"); }
#endif
