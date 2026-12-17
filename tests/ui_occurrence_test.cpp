// 同じ文字列ハイライトの条件判定 (occurrence) の単体テスト
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"
#if __has_include("editor/occurrence.cpp")
#include "editor/occurrence.cpp"

using editor::classifyOccurrenceSelection;

TEST_CASE("対象外の条件") {
    CHECK_FALSE(classifyOccurrenceSelection("", 1, std::nullopt, std::nullopt).valid);
    CHECK_FALSE(classifyOccurrenceSelection("   \t  ", 1, std::nullopt, std::nullopt).valid);
    CHECK_FALSE(classifyOccurrenceSelection("a\nb", 1, std::nullopt, std::nullopt).valid);
    CHECK_FALSE(classifyOccurrenceSelection("a\rb", 1, std::nullopt, std::nullopt).valid);
    CHECK_FALSE(classifyOccurrenceSelection("foo", 2, std::nullopt, std::nullopt).valid);
    CHECK_FALSE(classifyOccurrenceSelection(std::string(201, 'a'), 1, std::nullopt, std::nullopt).valid);
    CHECK(classifyOccurrenceSelection(std::string(200, 'a'), 1, std::nullopt, std::nullopt).valid);
}

TEST_CASE("単語一致と部分一致の判定") {
    // 行頭〜記号: 単語ちょうど
    {
        const auto q = classifyOccurrenceSelection("sum", 1, std::nullopt, ' ');
        CHECK(q.valid);
        CHECK(q.wholeWord);
    }
    // 記号に挟まれた識別子: 単語ちょうど
    {
        const auto q = classifyOccurrenceSelection("value_1", 1, '(', ')');
        CHECK(q.valid);
        CHECK(q.wholeWord);
    }
    // 単語の一部: 部分一致
    {
        const auto q = classifyOccurrenceSelection("su", 1, ' ', 'm');
        CHECK(q.valid);
        CHECK_FALSE(q.wholeWord);
    }
    {
        const auto q = classifyOccurrenceSelection("um", 1, 's', ';');
        CHECK(q.valid);
        CHECK_FALSE(q.wholeWord);
    }
    // 記号を含む選択: 部分一致
    {
        const auto q = classifyOccurrenceSelection("a + b", 1, ' ', ';');
        CHECK(q.valid);
        CHECK_FALSE(q.wholeWord);
    }
    // 日本語 (200 文字以内は有効)
    {
        std::string jp;
        for (int i = 0; i < 200; ++i) jp += "あ";
        CHECK(classifyOccurrenceSelection(jp, 1, ' ', ' ').valid);
        CHECK_FALSE(classifyOccurrenceSelection(jp + "あ", 1, ' ', ' ').valid);
    }
}
#else
TEST_CASE("未実装") { FAIL("editor/occurrence.cpp がない"); }
#endif
