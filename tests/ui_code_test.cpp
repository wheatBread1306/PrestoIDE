// U2: 補完、色、問題の一覧 (ウィンドウなし)
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"
#if __has_include("app/code_logic.cpp") && __has_include("ui/fuzzy.cpp")
#include "app/code_logic.cpp"
#include "ui/fuzzy.cpp"

using namespace app;

TEST_CASE("補完の絞り込み") {
    std::vector<lsp::CompletionItem> items(4);
    items[0].filterText = "emplace_back";
    items[1].filterText = "push_back";
    items[2].filterText = "pop_back";
    items[3].filterText = "back";
    CHECK(filterCompletions(items, "") == std::vector<int>{0, 1, 2, 3});
    const auto back = filterCompletions(items, "back");
    REQUIRE(back.size() == 4);
    CHECK(back[0] == 3);
    CHECK(filterCompletions(items, "pu") == std::vector<int>{1});
    CHECK(filterCompletions(items, "zz").empty());
    items.resize(2);
    items[0].filterText = items[1].filterText = "same";
    CHECK(filterCompletions(items, "sa") == std::vector<int>{0, 1});
    // 同じ前方一致なら、短さや大文字小文字でなく clangd の順 (values はローカル変数)
    items.resize(4);
    items[0].filterText = "values";
    items[1].filterText = "value";
    items[2].filterText = "my_value";
    items[3].filterText = "VA_LIST_WITH_A_VERY_LONG_NAME";
    CHECK(filterCompletions(items, "va") == std::vector<int>{0, 1, 3, 2});
    CHECK(filterCompletions(items, "value") == std::vector<int>{1, 0, 2});  // 完全一致は先
}

TEST_CASE("補完を出すとき") {
    CHECK(completionTrigger("    v") == '\0');
    CHECK(completionTrigger("foo(a") == '\0');
    CHECK(completionTrigger("x.") == '.');
    CHECK(completionTrigger("p->") == '>');
    CHECK(completionTrigger("std::") == ':');
    CHECK(completionTrigger("#include <") == '<');
    CHECK(completionTrigger("# include \"") == '"');
    CHECK(completionTrigger("#include \"a/") == '/');
    for (const char* s : {"", " ", "ab", "a >", "a<", "a ? b:", "1.", "3.1", "0x", "a/", "// v", "x = 1; // std::", "\"v", "\"a.", "f(1"}) {
        CAPTURE(s);
        CHECK_FALSE(completionTrigger(s));
    }
    CHECK(completionTrigger("f(\"//\", v") == '\0');  // 文字列の中の // はコメントではない
}

TEST_CASE("色") {
    lsp::SemanticToken t{};
    t.type = "function"; CHECK(tokenColor(t) == ui::theme::function);
    t.type = "method"; CHECK(tokenColor(t) == ui::theme::function);
    t.type = "property"; CHECK(tokenColor(t) == ui::theme::member);
    t.type = "class"; CHECK(tokenColor(t) == ui::theme::type);
    t.type = "macro"; CHECK(tokenColor(t) == ui::theme::macro);
    t.type = "unknown-kind"; CHECK_FALSE(tokenColor(t));
}

TEST_CASE("意味の色の一覧") {
    const std::vector<lsp::SemanticToken> tokens{{0, 0, 4, "type", false, false},     {0, 5, 1, "variable", false, false},
                                                 {0, 9, 1, "keyword", false, false},  {1, 2, 3, "function", false, false}};
    const auto line = [](int n) { return std::string(n == 0 ? "auto x = y;" : "  f()"); };
    const auto cpp = semanticColors(tokens, line);  // auto はキーワードの色のまま
    REQUIRE(cpp.size() == 1);
    CHECK(cpp[0].line == 1);
    CHECK(cpp[0].col == 2);
    CHECK(cpp[0].length == 3);
    CHECK(cpp[0].color == ui::theme::function);
    const auto other = semanticColors(tokens);  // ほかの言語では、型は型の色
    REQUIRE(other.size() == 2);
    CHECK(other[0].color == ui::theme::type);
    CHECK(semanticColors({}).empty());
}

TEST_CASE("Markdown を普通の文に") {
    CHECK(plainText("### function `area`\n\n---\n→ `int`\n\n\n\n```cpp\nint area(const Shape &s)\n```\n") ==
          "function area\n\n→ int\n\nint area(const Shape &s)");
    CHECK(plainText("```cpp\n**p = 1; // # not heading\n# define X\n```") == "**p = 1; // # not heading\n# define X");  // コードの中は触らない
    CHECK(plainText("") == "");
}

TEST_CASE("問題の一覧") {
    auto d = [](int line, lsp::Severity s, const char* m) {
        lsp::Diagnostic x; x.range = {{line, 2}, {line, 5}}; x.severity = s; x.message = m; return x;
    };
    auto tidy = d(0, lsp::Severity::Hint, "use nullptr");
    tidy.source = "clang-tidy";
    const std::filesystem::path a = L"S:\\p\\a.cpp", b = L"S:\\p\\b.cpp";
    const auto rows = mergeProblems(
        {{b, {d(4, lsp::Severity::Warning, "w"), d(1, lsp::Severity::Error, "e"), d(2, lsp::Severity::Hint, "h"), tidy}}},
        {{L"S:/P/B.cpp", 2, 3, project::Severity::Error, "C2065", "dup"},
         {a, 9, 0, project::Severity::Error, "C1", "build"},
         {a, 1, 0, project::Severity::Note, "", "note"},
         {{}, 0, 0, project::Severity::Error, "LNK2019", "link"}});
    REQUIRE(rows.size() == 5);
    CHECK(rows[0].severity == lsp::Severity::Error);
    CHECK(rows[2].severity == lsp::Severity::Error);
    CHECK(rows[3].severity == lsp::Severity::Warning);
    CHECK(rows[3].line == 5);
    CHECK(rows[3].col == 3);
    CHECK(rows[4].message == "use nullptr");
    CHECK(rows[4].severity == lsp::Severity::Hint);
    int clangd = 0, link = 0;
    for (const auto& r : rows) { clangd += !r.fromBuild; link += r.code == "LNK2019" && r.fromBuild; CHECK(r.message != "dup"); }
    CHECK(clangd == 3);
    CHECK(link == 1);
}
#else
TEST_CASE("未実装") { FAIL("app/code_logic.cpp がない"); }
#endif
