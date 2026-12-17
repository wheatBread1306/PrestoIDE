// DAP の検証用。行番号は tests/dap_session_test.cpp が "// @名前" の目印で探す
#include <cstdio>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

struct Point {
    int x = 0;
    int y = 0;
};

enum class Color { Red, Green, Blue };

int add(int a, int b) {
    int sum = a + b;  // @add
    return sum;
}

int loop(int count) {
    int total = 0;
    for (int i = 0; i < count; ++i) {
        total += i;  // @loop
    }
    return total;
}

int main(int argc, char** argv) {
    std::string mode = argc > 1 ? argv[1] : "normal";
    std::string text = "hello";  // @text
    std::string longText = "this string is longer than the small buffer";
    std::string japanese = "日本語の文字列";
    std::wstring wide = L"ワイド文字";
    std::vector<int> numbers{10, 20, 30};
    std::vector<Point> points{{1, 2}, {3, 4}};
    std::map<std::string, int> ages{{"alice", 30}, {"bob", 25}};
    std::unique_ptr<Point> owner = std::make_unique<Point>(Point{5, 6});
    std::optional<int> maybe = 7;
    Color color = Color::Green;
    const char* raw = "生の文字列";
    double pi = 3.25;
    std::printf("start 開始\n");  // @ready
    std::fflush(stdout);
    int sum = add(2, 3);  // @call
    int total = loop(10);
    std::fprintf(stderr, "stderr の行\n");
    if (mode == "throw") throw std::runtime_error("わざと投げた");  // @throw
    if (mode == "catch") {
        try {
            throw std::runtime_error("捕まえる");  // @caught
        } catch (const std::exception& e) {
            std::printf("caught %s\n", e.what());  // @handler
        }
    }
    if (mode == "null") {
        int* volatile p = nullptr;
        *p = 1;  // @null
    }
    if (mode == "break") __debugbreak();  // @break
    if (mode == "spin") {
        volatile bool go = true;
        while (go) {
        }
    }
    std::printf("sum=%d total=%d %s\n", sum, total, text.c_str());
    (void)color; (void)raw; (void)pi; (void)wide; (void)maybe; (void)longText; (void)japanese;
    return 7;  // @end
}
