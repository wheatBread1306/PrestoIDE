// 色を決まった数までにまとめる処理 (src/editor/color_quantize.cpp) の単体テスト
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include <set>

#include "editor/color_quantize.cpp"

using namespace editor;

TEST_CASE("色の種類が上限以下なら、色は変わらない") {
    const auto q = quantizeColors({0xFF0000, 0x00FF00, 0xFF0000, 0x0000FF}, 10);
    REQUIRE(q.index.size() == 4);
    CHECK(q.palette.size() == 3);
    CHECK(q.palette[static_cast<size_t>(q.index[0])] == 0xFF0000);
    CHECK(q.palette[static_cast<size_t>(q.index[1])] == 0x00FF00);
    CHECK(q.palette[static_cast<size_t>(q.index[3])] == 0x0000FF);
    CHECK(q.index[0] == q.index[2]);
}

TEST_CASE("上限を超えたら、上限までにまとめる") {
    std::vector<uint32_t> in;
    for (int i = 0; i < 256; ++i) in.push_back(static_cast<uint32_t>(i) << 16 | 0x0000);  // 赤の濃さが 256 段階
    const auto q = quantizeColors(in, 10);
    CHECK(q.palette.size() == 10);
    REQUIRE(q.index.size() == 256);
    std::set<int> used(q.index.begin(), q.index.end());
    CHECK(used.size() == 10);  // どの色の枠も使われる
    // 濃さの順は保たれる (薄い色が濃い色の枠に入らない)
    for (size_t i = 1; i < in.size(); ++i) CHECK(q.palette[static_cast<size_t>(q.index[i])] >= q.palette[static_cast<size_t>(q.index[i - 1])]);
    // まとめた色は、元の色のすぐ近く
    for (size_t i = 0; i < in.size(); ++i) {
        const int got = static_cast<int>(q.palette[static_cast<size_t>(q.index[i])] >> 16 & 255);
        CHECK(std::abs(got - static_cast<int>(i)) <= 16);
    }
}

TEST_CASE("色は入力の順に依らない") {
    const std::vector<uint32_t> a{0x102030, 0x112233, 0xF0F0F0, 0xE0E0E0, 0x00FF00, 0x00EE00, 0x0000FF};
    std::vector<uint32_t> b(a.rbegin(), a.rend());
    auto pa = quantizeColors(a, 3).palette, pb = quantizeColors(b, 3).palette;
    std::ranges::sort(pa);
    std::ranges::sort(pb);
    CHECK(pa == pb);
}

TEST_CASE("端の場合") {
    CHECK(quantizeColors({}, 10).palette.empty());
    CHECK(quantizeColors({}, 10).index.empty());
    const auto one = quantizeColors({0x112233, 0x445566}, 0);  // 0 は 1 として扱う
    CHECK(one.palette.size() == 1);
    CHECK(one.index == std::vector<int>{0, 0});
}
