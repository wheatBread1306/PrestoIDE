// U6: 全文検索 (ウィンドウなし)
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"
#if __has_include("app/search_core.cpp") && __has_include("editor/file_text.cpp")
#include <fstream>

#include "app/search_core.cpp"
#include "editor/file_text.cpp"

using namespace app;

TEST_CASE("1 つの文の検索") {
    const std::string t = "int Foo = foo;\r\nfoobar // 日本語\r\nx.foo()\n";
    auto r = searchText(t, {"foo"}, 100);
    REQUIRE(r.size() == 4);
    CHECK(r[0].line == 0);
    CHECK(r[0].col == 4);
    CHECK(r[0].length == 3);
    CHECK(r[2].lineText == "foobar // 日本語");
    CHECK(searchText(t, {"foo", true}, 100).size() == 3);
    CHECK(searchText(t, {"foo", true, true}, 100).size() == 2);
    CHECK(searchText(t, {"foo"}, 2).size() == 2);
    r = searchText(t, {"日本"}, 100);
    REQUIRE(r.size() == 1);
    CHECK(r[0].col == 10);
    CHECK(searchText(t, {"fo+\\b", false, false, true}, 100).size() == 3);
    CHECK(searchText(t, {"^", false, false, true}, 100).size() <= 4);  // 空の一致で止まらない
    CHECK(searchText(t, {""}, 100).empty());
    std::string error;
    CHECK(searchText(t, {"(", false, false, true}, 100, &error).empty());
    CHECK_FALSE(error.empty());
    CHECK(searchText(t, {"("}, 100).size() == 1);
}

TEST_CASE("ファイルの検索") {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / (L"検索 " + std::to_wstring(GetCurrentProcessId()));
    fs::create_directories(dir);
    auto put = [&](const wchar_t* n, const std::string& s) { std::ofstream(dir / n, std::ios::binary) << s; return dir / n; };
    const auto a = put(L"a.cpp", "needle\nneedle\n"), b = put(L"b.cpp", "nothing"), s = put(L"s.cpp", "// \x93\xFA\x96\x7B\n");
    core::EventQueue q;
    int hits = 0;
    bool done = false;
    auto run = [&](const char* text) {
        hits = 0;
        done = false;
        SearchJob job({a, b, s, dir / "none.cpp"}, {{b, "needle (未保存)"}}, {text}, q.poster(),
                      [&](std::vector<FileMatches> part) { for (auto& f : part) hits += static_cast<int>(f.matches.size()); },
                      [&](bool truncated, std::string error) { CHECK_FALSE(truncated); CHECK(error.empty()); done = true; });
        CHECK(q.runUntil([&] { return done; }, std::chrono::seconds(5)));
    };
    run("needle");
    CHECK(hits == 3);
    run("日本");  // Shift_JIS のファイルも
    CHECK(hits == 1);
    bool late = false;
    { SearchJob job({a}, {}, {"needle"}, q.poster(), [&](auto) { late = true; }, [&](bool, std::string) { late = true; }); }
    q.runUntil([] { return false; }, std::chrono::milliseconds(200));
    CHECK_FALSE(late);  // 破棄した後は呼ばれない
    std::error_code e;
    fs::remove_all(dir, e);
}
#else
TEST_CASE("未実装") { FAIL("app/search_core.cpp がない"); }
#endif
