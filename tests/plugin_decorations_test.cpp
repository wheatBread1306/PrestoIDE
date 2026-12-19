// プラグインがエディタの行につける背景色 (src/app/plugin_decorations.cpp) の単体テスト。画面のない部分だけ
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "app/plugin_decorations.cpp"

using namespace app;
namespace fs = std::filesystem;

namespace {
json::Value parse(const char* text) { return json::parse(text); }
}  // namespace

TEST_CASE("色の読み取り") {
    CHECK(parseHexColor("#FF8000") == 0xFF8000u);
    CHECK(parseHexColor("ff8000") == 0xFF8000u);
    CHECK(parseHexColor("#00000a") == 0x00000Au);
    for (const char* bad : {"", "#", "#FFF", "#FF80000", "#GG0000", "red", "# FF800"}) CHECK_FALSE(parseHexColor(bad).has_value());
}

TEST_CASE("lines の読み取り: 行は 1 始まりで受け、0 始まりで持つ") {
    std::string err;
    const auto ok = parseDecorationLines(parse(R"([{"line":1,"color":"#112233"},{"line":42,"color":"abcdef"}])"), &err);
    REQUIRE(ok.has_value());
    REQUIRE(ok->size() == 2);
    CHECK((*ok)[0] == DecorationLine{0, 0x112233});
    CHECK((*ok)[1] == DecorationLine{41, 0xABCDEF});
    CHECK(parseDecorationLines(parse("[]"), &err)->empty());
}

TEST_CASE("lines の読み取り: 不正なものは理由つきで断る") {
    struct Case { const char* json; const char* mentions; };
    for (const auto& c : {Case{R"({"line":1})", "array"},
                          Case{R"([1])", "lines[0]"},
                          Case{R"([{"line":0,"color":"#000000"}])", "line"},
                          Case{R"([{"line":-3,"color":"#000000"}])", "line"},
                          Case{R"([{"color":"#000000"}])", "line"},
                          Case{R"([{"line":1,"color":"blue"}])", "color"},
                          Case{R"([{"line":1,"color":"#000000"},{"line":2}])", "lines[1]"}}) {
        std::string err;
        CHECK_FALSE(parseDecorationLines(parse(c.json), &err).has_value());
        CHECK_MESSAGE(err.find(c.mentions) != std::string::npos, c.json, " -> ", err);
    }
    std::string err;
    CHECK_FALSE(parseDecorationLines(parse(R"([{"line":1,"color":"#000000"},{"line":2,"color":"#000000"}])"), &err, 1).has_value());
    CHECK(err.find("too many") != std::string::npos);
}

TEST_CASE("所有者ごとに置き換える・消す") {
    PluginDecorations d;
    const fs::path f = L"C:\\proj\\a.cpp";
    CHECK(d.merged(f).empty());
    d.set("vtune", f, {{3, 0xFF0000}, {1, 0x00FF00}});
    CHECK(d.merged(f) == std::vector<DecorationLine>{{1, 0x00FF00}, {3, 0xFF0000}});  // 行の順
    d.set("vtune", f, {{5, 0x0000FF}});  // 置き換え
    CHECK(d.merged(f) == std::vector<DecorationLine>{{5, 0x0000FF}});
    d.set("vtune", f, {});  // 空で消す
    CHECK(d.merged(f).empty());
}

TEST_CASE("ファイルの区別は、大文字小文字と区切りの違いを無視する") {
    PluginDecorations d;
    d.set("p", L"C:\\Proj\\A.cpp", {{0, 0x111111}});
    CHECK(d.merged(L"c:/proj/a.cpp").size() == 1);
    CHECK(d.merged(L"C:\\proj\\b.cpp").empty());
}

TEST_CASE("所有者が重なった行は、あとから付けた方が勝つ") {
    PluginDecorations d;
    const fs::path f = L"C:\\proj\\a.cpp";
    d.set("first", f, {{1, 0x111111}, {2, 0x222222}});
    d.set("second", f, {{2, 0xAAAAAA}, {3, 0x333333}});
    CHECK(d.merged(f) == std::vector<DecorationLine>{{1, 0x111111}, {2, 0xAAAAAA}, {3, 0x333333}});
    // first が付け直すと、今度は first が勝つ
    d.set("first", f, {{2, 0x222222}});
    CHECK(d.merged(f) == std::vector<DecorationLine>{{2, 0x222222}, {3, 0x333333}});
}

TEST_CASE("所有者の分をすべて消す") {
    PluginDecorations d;
    d.set("a", L"C:\\x\\1.cpp", {{0, 1}});
    d.set("a", L"C:\\x\\2.cpp", {{0, 1}});
    d.set("b", L"C:\\x\\1.cpp", {{9, 2}});
    const auto files = d.clearOwner("a");
    CHECK(files.size() == 2);  // 反映し直すファイル
    CHECK(d.merged(L"C:\\x\\1.cpp") == std::vector<DecorationLine>{{9, 2}});  // b の分は残る
    CHECK(d.merged(L"C:\\x\\2.cpp").empty());
    CHECK(d.clearOwner("a").empty());
}
