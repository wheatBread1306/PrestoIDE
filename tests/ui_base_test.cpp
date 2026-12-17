// U0: キーの変換と絞り込みの点数 (ウィンドウなし)
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"
#if __has_include("ui/keys.cpp") && __has_include("ui/fuzzy.cpp")
#include "ui/keys.cpp"
#include "ui/fuzzy.cpp"

TEST_CASE("キーの変換") {
    const auto c = ui::parseChord("ctrl+SHIFT+f9");
    REQUIRE(c);
    CHECK(*c == ui::KeyChord{VK_F9, true, true, false});
    CHECK(ui::chordText(*c) == "Ctrl+Shift+F9");
    CHECK(ui::parseChord("Alt+1") == ui::KeyChord{'1', false, false, true});
    CHECK(ui::parseChord("Ctrl+Slash")->vk == VK_OEM_2);
    CHECK(ui::parseChord("Esc") == ui::KeyChord{VK_ESCAPE});
    for (const char* s : {"Ctrl+Alt+Shift+A", "F24", "Alt+Enter", "Ctrl+Space", "Alt+Left", "PageDown", "Insert", "Delete", "Backspace",
                          "Menu", "Ctrl+Minus", "Ctrl+Equal", "BracketLeft", "Shift+Tab", "0"}) {
        CAPTURE(s);
        REQUIRE(ui::parseChord(s));
        CHECK(ui::chordText(*ui::parseChord(s)) == s);
    }
    for (const char* s : {"", "Ctrl+", "+A", "Ctrl", "F25", "F0", "Ctrl+AB", "Hyper+A", "Ctrl+A+B"}) {
        CAPTURE(s);
        CHECK_FALSE(ui::parseChord(s));
    }
}

TEST_CASE("絞り込みの点数") {
    using ui::fuzzyScore;
    CHECK(fuzzyScore("", "abc") == 0);
    CHECK(fuzzyScore("x", "abc") == -1);
    CHECK(fuzzyScore("ba", "abc") == -1);
    CHECK(fuzzyScore("abcd", "abc") == -1);
    CHECK(fuzzyScore("size", "size") > fuzzyScore("size", "size_type"));
    CHECK(fuzzyScore("push", "push_back") > fuzzyScore("push", "xpush"));
    CHECK(fuzzyScore("pb", "push_back") > fuzzyScore("pb", "lipbalm"));
    CHECK(fuzzyScore("gF", "getFile") > fuzzyScore("gF", "bagful"));
    CHECK(fuzzyScore("ack", "back") > fuzzyScore("ack", "abcxk"));
    CHECK(fuzzyScore("main", "src/main.cpp") > fuzzyScore("main", "domains/x.cpp"));
    CHECK(fuzzyScore("ab", "ab_c") > fuzzyScore("ab", "ab_cdefg"));
    CHECK(fuzzyScore("Size", "Size_t") > fuzzyScore("Size", "size_t"));
    CHECK(fuzzyScore("SIZE", "size") >= 0);
}
#else
TEST_CASE("未実装") { FAIL("ui/keys.cpp と ui/fuzzy.cpp がない"); }
#endif
