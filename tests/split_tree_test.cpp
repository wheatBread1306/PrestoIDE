#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "editor/split_tree.cpp"

using namespace editor;

namespace {

SplitRect rectOf(const std::vector<std::pair<int, SplitRect>>& list, int id) {
    for (const auto& [leaf, r] : list)
        if (leaf == id) return r;
    return {};
}

}  // namespace

TEST_CASE("SplitTree: 基本の分割と矩形計算") {
    SplitTree t(1);
    const SplitRect box{0, 0, 1005, 600};

    CHECK(t.count() == 1);
    CHECK(t.leaves() == std::vector<int>{1});
    CHECK(t.sashes(box, 5.0f).empty());

    // 右に分割
    REQUIRE(t.split(1, Direction::Right, 2));
    CHECK(t.count() == 2);
    CHECK(t.leaves() == std::vector<int>{1, 2});
    auto r = t.layout(box, 5.0f);
    CHECK(rectOf(r, 1).x == doctest::Approx(0.0f));
    CHECK(rectOf(r, 1).w == doctest::Approx(500.0f));
    CHECK(rectOf(r, 2).x == doctest::Approx(505.0f));
    CHECK(rectOf(r, 2).w == doctest::Approx(500.0f));

    // 同じ向きなら兄弟に入り、均等に並んでいたなら均等のまま
    REQUIRE(t.split(2, Direction::Right, 3));
    CHECK(t.leaves() == std::vector<int>{1, 2, 3});
    const SplitRect box3{0, 0, 1010, 600};
    r = t.layout(box3, 5.0f);
    CHECK(rectOf(r, 1).w == doctest::Approx(1000.0f / 3.0f));
    CHECK(rectOf(r, 2).w == doctest::Approx(1000.0f / 3.0f));
    CHECK(rectOf(r, 3).w == doctest::Approx(1000.0f / 3.0f));

    // 均等化
    t.equalize();
    r = t.layout(box3, 5.0f);
    CHECK(rectOf(r, 1).w == doctest::Approx(1000.0f / 3.0f));
    CHECK(rectOf(r, 2).w == doctest::Approx(1000.0f / 3.0f));
    CHECK(rectOf(r, 3).w == doctest::Approx(1000.0f / 3.0f));

    // 重複 ID や存在しない葉は失敗する
    CHECK_FALSE(t.split(1, Direction::Right, 2));
    CHECK_FALSE(t.split(99, Direction::Right, 4));
    CHECK_FALSE(t.split(1, Direction::Right, 0));
}

TEST_CASE("SplitTree: 入れ子の分割・削除と節の潰し") {
    SplitTree t(1);
    REQUIRE(t.split(1, Direction::Right, 2));
    REQUIRE(t.split(2, Direction::Down, 3));
    CHECK(t.leaves() == std::vector<int>{1, 2, 3});

    const SplitRect box{0, 0, 1005, 605};
    auto r = t.layout(box, 5.0f);
    CHECK(rectOf(r, 2).y == doctest::Approx(0.0f));
    CHECK(rectOf(r, 2).h == doctest::Approx(300.0f));
    CHECK(rectOf(r, 3).y == doctest::Approx(305.0f));
    CHECK(rectOf(r, 3).h == doctest::Approx(300.0f));

    // 3 を消すと縦の節が潰れて 1 と 2 だけに戻る
    REQUIRE(t.remove(3));
    CHECK(t.leaves() == std::vector<int>{1, 2});
    CHECK(t.sashes(box, 5.0f).size() == 1);

    // 2 を消すと 1 だけになり、最後の 1 枚は消せない
    REQUIRE(t.remove(2));
    CHECK(t.leaves() == std::vector<int>{1});
    CHECK_FALSE(t.remove(1));
}

TEST_CASE("SplitTree: しきいの移動と最小サイズ") {
    SplitTree t(1);
    REQUIRE(t.split(1, Direction::Right, 2));
    const SplitRect box{0, 0, 1005, 600};
    auto sashes = t.sashes(box, 5.0f);
    REQUIRE(sashes.size() == 1);
    CHECK(sashes[0].dir == SplitDir::Horizontal);
    CHECK(sashes[0].rect.x == doctest::Approx(500.0f));
    CHECK(sashes[0].rect.w == doctest::Approx(5.0f));

    // 右に大きく動かしても右の葉が 160 DIP 以上残る
    REQUIRE(t.moveSash(sashes[0], 1000.0f, box, 5.0f));
    auto r = t.layout(box, 5.0f);
    CHECK(rectOf(r, 2).w == doctest::Approx(160.0f));
    CHECK(rectOf(r, 1).w == doctest::Approx(840.0f));

    // 左に大きく動かしても左の葉が 160 DIP 以上残る
    sashes = t.sashes(box, 5.0f);
    REQUIRE(t.moveSash(sashes[0], -1000.0f, box, 5.0f));
    r = t.layout(box, 5.0f);
    CHECK(rectOf(r, 1).w == doctest::Approx(160.0f));
    CHECK(rectOf(r, 2).w == doctest::Approx(840.0f));

    // 縦の最小高 100 DIP
    REQUIRE(t.split(2, Direction::Down, 3));
    sashes = t.sashes(box, 5.0f);
    const auto vIt = std::ranges::find_if(sashes, [](const Sash& s) { return s.dir == SplitDir::Vertical; });
    REQUIRE(vIt != sashes.end());
    REQUIRE(t.moveSash(*vIt, 1000.0f, box, 5.0f));
    r = t.layout(box, 5.0f);
    CHECK(rectOf(r, 3).h == doctest::Approx(100.0f));
}

TEST_CASE("SplitTree: 4 方向の隣の葉") {
    SplitTree t(1);
    REQUIRE(t.split(1, Direction::Right, 2));
    REQUIRE(t.split(2, Direction::Down, 3));
    const SplitRect box{0, 0, 1005, 605};

    CHECK(t.neighbor(1, Direction::Right, box, 5.0f).has_value());
    CHECK_FALSE(t.neighbor(1, Direction::Left, box, 5.0f).has_value());
    CHECK(t.neighbor(2, Direction::Left, box, 5.0f) == 1);
    CHECK(t.neighbor(2, Direction::Down, box, 5.0f) == 3);
    CHECK_FALSE(t.neighbor(2, Direction::Up, box, 5.0f).has_value());
    CHECK(t.neighbor(3, Direction::Up, box, 5.0f) == 2);
    CHECK(t.neighbor(3, Direction::Left, box, 5.0f) == 1);
}

TEST_CASE("SplitTree: JSON 保存と復元、壊れた入力への耐性") {
    SplitTree t(1);
    REQUIRE(t.split(1, Direction::Right, 2));
    REQUIRE(t.split(2, Direction::Down, 3));
    const auto j = t.toJson();

    int maxId = 0;
    const auto restored = SplitTree::fromJson(j, &maxId);
    REQUIRE(restored.has_value());
    CHECK(maxId == 3);
    CHECK(restored->leaves() == std::vector<int>{1, 2, 3});

    // 壊れた入力
    CHECK_FALSE(SplitTree::fromJson(json::Value()).has_value());
    CHECK_FALSE(SplitTree::fromJson(json::parse("{}")).has_value());
    CHECK_FALSE(SplitTree::fromJson(json::parse(R"({"leaf":-1})")).has_value());
    CHECK_FALSE(SplitTree::fromJson(json::parse(R"({"dir":"x","children":[{"leaf":1}]})")).has_value());
    CHECK_FALSE(SplitTree::fromJson(json::parse(R"({"dir":"h","children":[]})")).has_value());

    // 重複した葉や不正な比率が混ざっていても安全に復元できる
    const auto partial = SplitTree::fromJson(
        json::parse(R"({"dir":"h","ratios":[-5,0,2],"children":[{"leaf":1},{"leaf":1},{"leaf":2}]})"));
    REQUIRE(partial.has_value());
    CHECK(partial->leaves() == std::vector<int>{1, 2});
}
