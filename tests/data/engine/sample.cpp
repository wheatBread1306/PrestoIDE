#include "util.h"

#include <cstdio>
#include <vector>

int external(int value);  // 別のファイルにある関数

namespace demo {
struct Point { int x, y; };
static int helper(int v) { return v * 7 + 1; }
int len2(const Point& p) {
    return p.x * p.x + p.y * p.y;
}
template <class T> T sumAll(const std::vector<T>& v) {
    T s{};
    for (const T& e : v) s += e;
    return s;
}
}  // namespace demo

int useHeader(int n) {
    const int a = demo::helper(n);
    return addFromHeader(a, n);
}

double kTable(double x) { return x * 3.25 + 0.5; }

int 日本語の関数(int n) {
    return external(n) + 1;
}

int pick(int n) {
    switch (n) {
        case 0: return external(10);
        case 1: std::puts("one"); return 7;
        case 2: return external(30) * 3;
        case 3: std::puts("three"); return 9;
        case 4: return external(50) - 5;
        case 5: return n + external(60);
        default: return 0;
    }
}

int total(const std::vector<int>& v) { return demo::sumAll(v); }
