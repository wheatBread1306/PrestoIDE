#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "core/json.h"
#include "lsp/convert.h"

TEST_CASE("utf16ToByte と byteToUtf16") {
    SUBCASE("ASCII") {
        const std::string_view line = "hello";
        CHECK(lsp::detail::utf16ToByte(line, 0) == 0);
        CHECK(lsp::detail::utf16ToByte(line, 2) == 2);
        CHECK(lsp::detail::utf16ToByte(line, 5) == 5);
        CHECK(lsp::detail::utf16ToByte(line, 99) == 5);
        CHECK(lsp::detail::utf16ToByte(line, -3) == 0);

        CHECK(lsp::detail::byteToUtf16(line, 0) == 0);
        CHECK(lsp::detail::byteToUtf16(line, 2) == 2);
        CHECK(lsp::detail::byteToUtf16(line, 5) == 5);
        CHECK(lsp::detail::byteToUtf16(line, 99) == 5);
        CHECK(lsp::detail::byteToUtf16(line, -3) == 0);
    }

    SUBCASE("日本語") {
        const std::string_view line = "あいう";
        CHECK(lsp::detail::utf16ToByte(line, 0) == 0);
        CHECK(lsp::detail::utf16ToByte(line, 1) == 3);
        CHECK(lsp::detail::utf16ToByte(line, 2) == 6);
        CHECK(lsp::detail::utf16ToByte(line, 3) == 9);
        CHECK(lsp::detail::utf16ToByte(line, 10) == 9);

        CHECK(lsp::detail::byteToUtf16(line, 0) == 0);
        CHECK(lsp::detail::byteToUtf16(line, 3) == 1);
        CHECK(lsp::detail::byteToUtf16(line, 6) == 2);
        CHECK(lsp::detail::byteToUtf16(line, 9) == 3);
        CHECK(lsp::detail::byteToUtf16(line, 100) == 3);
    }

    SUBCASE("サロゲートペア") {
        const std::string_view line = "a😀b";
        CHECK(lsp::detail::utf16ToByte(line, 0) == 0);
        CHECK(lsp::detail::utf16ToByte(line, 1) == 1);
        CHECK(lsp::detail::utf16ToByte(line, 2) == 1);  // サロゲートペアの途中は文字の境界に戻す
        CHECK(lsp::detail::utf16ToByte(line, 3) == 5);
        CHECK(lsp::detail::utf16ToByte(line, 4) == 6);
        CHECK(lsp::detail::utf16ToByte(line, 10) == 6);

        CHECK(lsp::detail::byteToUtf16(line, 0) == 0);
        CHECK(lsp::detail::byteToUtf16(line, 1) == 1);
        CHECK(lsp::detail::byteToUtf16(line, 5) == 3);
        CHECK(lsp::detail::byteToUtf16(line, 6) == 4);
        CHECK(lsp::detail::byteToUtf16(line, 20) == 4);
    }

    SUBCASE("空行") {
        CHECK(lsp::detail::utf16ToByte("", 0) == 0);
        CHECK(lsp::detail::utf16ToByte("", 5) == 0);
        CHECK(lsp::detail::byteToUtf16("", 0) == 0);
        CHECK(lsp::detail::byteToUtf16("", 5) == 0);
    }
}

TEST_CASE("parseSignature の UTF-16 変換") {
    // "fn(あ, b)" -> "b" は UTF-16 で [6, 7]、UTF-8 バイトで [8, 9]
    const json::Value sig = json::parse(R"json({
        "signatures": [{
            "label": "fn(あ, b)",
            "parameters": [
                {"label": [3, 4]},
                {"label": [6, 7]}
            ]
        }],
        "activeSignature": 0,
        "activeParameter": 1
    })json");
    const auto utf16Parsed = lsp::detail::parseSignature(sig, true);
    CHECK(utf16Parsed.activeStart == 8);
    CHECK(utf16Parsed.activeEnd == 9);
    CHECK(utf16Parsed.label.substr(utf16Parsed.activeStart, utf16Parsed.activeEnd - utf16Parsed.activeStart) == "b");

    // utf8 (utf16 = false) ではそのまま
    const auto utf8Parsed = lsp::detail::parseSignature(sig, false);
    CHECK(utf8Parsed.activeStart == 6);
    CHECK(utf8Parsed.activeEnd == 7);
}

TEST_CASE("tokensToByte") {
    std::vector<lsp::SemanticToken> t{{0, 0, 3, "a", false, false}, {2, 3, 2, "b", false, false}, {2, 5, 1, "c", false, false},
                                      {9, 1, 1, "d", false, false}};
    lsp::detail::tokensToByte(t, "int\r\n\r\nあい うえ");
    CHECK(t[0].col == 0);
    CHECK(t[0].length == 3);
    CHECK(t[1].col == 7);  // "あい " の後
    CHECK(t[1].length == 6);
    CHECK(t[2].col == 13);  // 行末より先は行末に丸める
    CHECK(t[2].length == 0);
    CHECK(t[3].length == 0);  // 無い行は塗らない
}
