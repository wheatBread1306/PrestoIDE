#include "shape.h"
#include <string>
#include <vector>

int useAll() {
    const char* label = "日本語"; Shape shape(/*@jp*/label);
    int* pointer = /*@null*/0;
    std::vector<std::string> words{"a", "b"};
    /*@member*/words.size();
    int total = /*@call*/scale(1, /*@arg*/2);
    for (const std::string /*@copy*/word : words) total += static_cast<int>(word.size());
    total += /*@typo*/totl;
    return total + (pointer ? 1 : 0) + static_cast<int>(shape.area());
}
double ratio(int a, int b) { return a / b; }
void discard() { std::string("x"); useAll(); }  // 最後の文だと bugprone-unused-raii は出ない
