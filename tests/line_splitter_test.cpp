// プラグインの出力の行分けと、その上限
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include <string>
#include <vector>

#include "app/line_splitter.h"

using Lines = std::vector<std::string>;

TEST_CASE("どこで切れて届いても行に分ける") {
    app::LineSplitter s;
    Lines got;
    const auto add = [&](std::string_view line) { got.emplace_back(line); };
    for (const char c : std::string("a\r\nbc\n\nd")) s.feed(std::string_view(&c, 1), add);
    s.flush(add);
    CHECK(got == Lines{"a", "bc", "", "d"});
}

TEST_CASE("上限を超えた行は渡さず、以後も受け付けない") {
    app::LineSplitter s;
    s.maxLine = 8;
    Lines got;
    const auto add = [&](std::string_view line) { got.emplace_back(line); };
    s.feed("12345678\nabc", add);
    CHECK_FALSE(s.overflowed);
    s.feed("defghi\nok\n", add);
    CHECK(s.overflowed);
    CHECK(s.buf.empty());
    s.feed("ok\n", add);
    s.flush(add);
    CHECK(got == Lines{"12345678"});
}

TEST_CASE("記録の長い行は分けて渡す") {
    app::LineSplitter s;
    s.maxLine = 4;
    s.splitLong = true;
    Lines got;
    const auto add = [&](std::string_view line) { got.emplace_back(line); };
    s.feed("abcdefghij\nk\n", add);
    CHECK_FALSE(s.overflowed);
    CHECK(got == Lines{"abcd", "efgh", "ij", "k"});
}
