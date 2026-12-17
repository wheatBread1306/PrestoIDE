// U1: 文字コード、改行、編集の適用 (ウィンドウなし)
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"
#if __has_include("editor/file_text.cpp")
#include "editor/file_text.cpp"

using namespace editor;
using namespace std::string_literals;

TEST_CASE("文字コードの判定と往復") {
    const std::string utf8 = "// 日本語 \xF0\x9F\x98\x80\nint a;\n";
    const std::string sjis = "// \x93\xFA\x96\x7B\x8C\xEA\r\nint a;\r\n";  // 日本語
    struct { std::string bytes; Encoding encoding; std::string text; } cases[] = {
        {utf8, Encoding::Utf8, utf8},
        {"\xEF\xBB\xBF" + utf8, Encoding::Utf8Bom, utf8},
        {sjis, Encoding::Cp932, "// 日本語\r\nint a;\r\n"},
        {"\xFF\xFE" + "a\0\n\0"s, Encoding::Utf16Le, "a\n"},
        {"\xFE\xFF" + "\0a\0\n"s, Encoding::Utf16Be, "a\n"},
        {"", Encoding::Utf8, ""},
    };
    for (const auto& c : cases) {
        const auto d = decodeFile(c.bytes);
        REQUIRE(d);
        CAPTURE(encodingName(c.encoding));
        CHECK(d->encoding == c.encoding);
        CHECK(d->text == c.text);
        CHECK(encodeFile(d->text, d->encoding) == c.bytes);
    }
    CHECK_FALSE(decodeFile("MZ\0\0\1\2"s));                  // バイナリ
    CHECK_FALSE(decodeFile("a\xFF\xFF\x81"s));               // どれでもない
    CHECK_FALSE(encodeFile("\xF0\x9F\x98\x80", Encoding::Cp932));  // 表せない (似た文字や ? に変えない)
    CHECK(std::string(encodingName(Encoding::Utf8)) == "UTF-8");
}

TEST_CASE("改行の判定") {
    CHECK(decodeFile("a\nb\n")->eol == Eol::Lf);
    CHECK(decodeFile("a\r\nb\r\n")->eol == Eol::CrLf);
    CHECK(decodeFile("a\r\nb\nc\n")->eol == Eol::Lf);
    CHECK(decodeFile("a\r\nb\nc\n")->text == "a\r\nb\nc\n");  // 混在も保つ
    CHECK(decodeFile("a")->eol == Eol::CrLf);
}

TEST_CASE("編集の適用") {
    const std::string t = "ab\r\ncd\r\nef";
    CHECK(applyEdits(t, {}) == t);
    CHECK(applyEdits(t, {{{{1, 0}, {1, 2}}, "XYZ"}}) == "ab\r\nXYZ\r\nef");
    CHECK(applyEdits(t, {{{{0, 1}, {0, 1}}, "1"}, {{{2, 0}, {2, 1}}, ""}}) == "a1b\r\ncd\r\nf");
    CHECK(applyEdits(t, {{{{2, 0}, {2, 1}}, ""}, {{{0, 1}, {0, 1}}, "1"}}) == "a1b\r\ncd\r\nf");  // 順序によらない
    CHECK(applyEdits(t, {{{{0, 0}, {0, 0}}, "1"}, {{{0, 0}, {0, 0}}, "2"}}) == "12ab\r\ncd\r\nef");
    CHECK(applyEdits(t, {{{{0, 2}, {1, 0}}, ""}}) == "abcd\r\nef");
    CHECK(applyEdits(t, {{{{0, 99}, {0, 99}}, "!"}}) == "ab!\r\ncd\r\nef");
    CHECK(applyEdits(t, {{{{99, 0}, {99, 0}}, "!"}}) == t + "!");
    CHECK(applyEdits("", {{{{0, 0}, {0, 0}}, "x"}}) == "x");
}

TEST_CASE("種類") {
    CHECK(languageOf(L"S:\\x\\A.CPP") == Language::Cpp);
    CHECK(languageOf("CMakeLists.txt") == Language::Cmake);
    CHECK(languageOf("a.cmake") == Language::Cmake);
    CHECK(languageOf("a.json") == Language::Json);
    CHECK(languageOf("a.txt") == Language::Plain);
    CHECK(languageIdOf("a.txt") == "plaintext");
    CHECK(languageOf("a.ts") == Language::Js);
    CHECK(languageIdOf("a.ts") == "typescript");
    CHECK(languageOf("a.tsx") == Language::Js);
    CHECK(languageIdOf("a.tsx") == "typescriptreact");
    CHECK(languageOf("a.mjs") == Language::Js);
    CHECK(languageIdOf("a.mjs") == "javascript");
    CHECK(languageOf("a.astro") == Language::Plain);  // フレームワークの拡張子は本体に持たない (同梱プラグイン web が宣言する)
    CHECK(languageOf("a.html") == Language::Html);
    CHECK(languageIdOf("a.html") == "html");
    CHECK(languageOf("a.css") == Language::Css);
    CHECK(languageOf("a.scss") == Language::Css);
    CHECK(languageOf("a.ini") == Language::Props);
    CHECK(languageOf("a.hlsl") == Language::Cpp);
    CHECK(isCppFile("a.hpp"));
    CHECK_FALSE(isCppFile("a.py"));

    setPluginLanguages({
        {"mdx", {L".mdx"}, Language::Markdown, {}, {}},
        {"fake-cpp", {L".cpp"}, Language::Plain, {}, {}},
    });
    CHECK(languageOf("a.mdx") == Language::Markdown);
    CHECK(languageIdOf("a.mdx") == "mdx");
    CHECK(languageOf("a.cpp") == Language::Cpp);
    CHECK(languageIdOf("a.cpp") == "cpp");
    setPluginLanguages({});
    CHECK(languageOf("a.mdx") == Language::Plain);
}
#else
TEST_CASE("未実装") { FAIL("editor/file_text.cpp がない"); }
#endif
