// U5: ブレークポイントの記録 (ウィンドウなし)
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"
#if __has_include("app/debug_model.cpp")
#include "app/debug_model.cpp"
#include "app/debug_text.cpp"

using app::BreakpointModel;

TEST_CASE("終わりの来ない Traceback は溜め続けない") {
    app::AdapterNoise noise;
    std::string out = noise.feed("Traceback (most recent call last):\n");
    CHECK(out.empty());
    size_t fed = 0;
    for (int i = 0; i < 100 && out.empty(); ++i) {
        const std::string more = "  " + std::string(4096, 'x') + "\n";
        fed += more.size();
        out = noise.feed(more);
    }
    CHECK_FALSE(out.empty());
    CHECK(fed <= 80 * 1024);
}

TEST_CASE("ブレークポイント") {
    BreakpointModel m;
    const std::filesystem::path f = L"S:\\日本 語\\a.cpp", same = L"s:/日本 語/A.cpp", g = L"S:\\b.cpp";
    CHECK(m.toggle(f, 10));
    CHECK(m.toggle(same, 5));
    REQUIRE(m.of(f).size() == 2);
    CHECK(m.of(f)[0].line == 5);
    m.setCondition(f, 10, "i > 3");
    m.setCondition(g, 1, "x");
    CHECK(m.all().size() == 2);

    m.syncLines(f, {12, 6});  // 上に 1 行、間に 1 行
    REQUIRE(m.of(f).size() == 2);
    CHECK(m.of(f)[0].line == 6);
    CHECK(m.of(f)[0].condition == "");
    CHECK(m.of(f)[1].line == 12);
    CHECK(m.of(f)[1].condition == "i > 3");

    BreakpointModel n;
    n.toggle(L"S:\\old.cpp", 1);
    n.fromJson(m.toJson());
    CHECK(n.all().size() == 2);
    CHECK(n.of(same)[1].condition == "i > 3");

    m.syncLines(f, {12});
    REQUIRE(m.of(f).size() == 1);
    CHECK(m.of(f)[0].condition == "i > 3");
    m.syncLines(f, {7, 7});
    CHECK(m.of(f).size() == 1);
    CHECK_FALSE(m.toggle(f, 7));
    CHECK(m.of(f).empty());
    CHECK(m.all().size() == 1);

    n.fromJson(json::Value("broken"));
    CHECK(n.all().empty());
}
#else
TEST_CASE("未実装") { FAIL("app/debug_model.cpp がない"); }
#endif
