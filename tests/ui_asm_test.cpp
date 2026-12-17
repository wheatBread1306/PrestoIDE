// U4: ソースとアセンブリの対応 (ウィンドウなし)
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"
#if __has_include("app/asm_map.cpp")
#include "app/asm_map.cpp"

using namespace app;

namespace {
std::vector<AsmRow> sample() {
    std::vector<AsmRow> r;
    auto add = [&](int line, bool fn = false) { AsmRow x; x.sourceLine = line; x.isFunction = fn; r.push_back(x); };
    add(0, true);              // 0: f
    add(0); add(5); add(5); add(0); add(7);  // 1..5
    add(0, true);              // 6: g
    add(0); add(5); add(0);    // 7..9 (インライン展開で 5 行目がもう一度)
    add(0, true); add(0);      // 10..11: h (対応なし)
    return r;
}
}  // namespace

TEST_CASE("行の対応") {
    const auto r = sample();
    CHECK(rowsForLine(r, 5) == std::vector<int>{2, 3, 8});
    CHECK(rowsForLine(r, 6).empty());
    CHECK(rowsForLine(r, 0).empty());
    CHECK(bestRow(r, 5, 0) == 2);
    CHECK(bestRow(r, 5, 9) == 8);
    CHECK(bestRow(r, 6, 0) == 5);    // 次の行 (7)
    CHECK(bestRow(r, 99, 0) == 5);   // 前の行 (7)
    CHECK(bestRow(r, 1, 100) == 8);  // 次の行 (5) のうち近いもの
    CHECK(bestRow({}, 5, 0) == -1);

    CHECK(sourceLineAt(r, 2) == 5);
    CHECK(sourceLineAt(r, 4) == 5);  // 上を優先
    CHECK(sourceLineAt(r, 1) == 5);  // 上に無ければ下
    CHECK(sourceLineAt(r, 0) == 5);
    CHECK(sourceLineAt(r, 7) == 5);
    CHECK(sourceLineAt(r, 6) == 5);
    CHECK(sourceLineAt(r, 11) == 0);  // 関数を越えない
    CHECK(sourceLineAt(r, -1) == 0);
    CHECK(sourceLineAt(r, 99) == 0);
}

TEST_CASE("色の割り当て") {
    const auto t = tintIndexes(sample());
    REQUIRE(t.size() == 8);
    CHECK(t[5] == 0);
    CHECK(t[6] == -1);
    CHECK(t[7] == 1);
    CHECK(t[0] == -1);
    std::vector<AsmRow> many(10);
    for (int i = 0; i < 10; ++i) many[i].sourceLine = 10 - i;
    CHECK(tintIndexes(many)[9] == 0);  // 8 色で一周
    CHECK(tintIndexes({}).size() <= 1);
}
#else
TEST_CASE("未実装") { FAIL("app/asm_map.cpp がない"); }
#endif
