#include "terminal/box_glyphs.h"

#include <algorithm>

namespace terminal {
namespace {

// 左・上・右・下の腕の太さ。0 なし、1 細、2 太、3 二重。点線と斜線は別に描くので 0000
constexpr const char* kArms[128] = {
    "1010", "2020", "0101", "0202", "0000", "0000", "0000", "0000",  // 2500
    "0000", "0000", "0000", "0000", "0011", "0021", "0012", "0022",  // 2508
    "1001", "2001", "1002", "2002", "0110", "0120", "0210", "0220",  // 2510
    "1100", "2100", "1200", "2200", "0111", "0121", "0211", "0112",  // 2518
    "0212", "0221", "0122", "0222", "1101", "2101", "1201", "1102",  // 2520
    "1202", "2201", "2102", "2202", "1011", "2011", "1021", "2021",  // 2528
    "1012", "2012", "1022", "2022", "1110", "2110", "1120", "2120",  // 2530
    "1210", "2210", "1220", "2220", "1111", "2111", "1121", "2121",  // 2538
    "1211", "1112", "1212", "2211", "1221", "2112", "1122", "2221",  // 2540
    "2122", "2212", "1222", "2222", "0000", "0000", "0000", "0000",  // 2548
    "3030", "0303", "0031", "0013", "0033", "3001", "1003", "3003",  // 2550
    "0130", "0310", "0330", "3100", "1300", "3300", "0131", "0313",  // 2558
    "0333", "3101", "1303", "3303", "3031", "1013", "3033", "3130",  // 2560
    "1310", "3330", "3131", "1313", "3333", "0011", "1001", "1100",  // 2568
    "0110", "0000", "0000", "0000", "1000", "0100", "0010", "0001",  // 2570
    "2000", "0200", "0020", "0002", "1020", "0102", "2010", "0201",  // 2578
};

struct Span {
    int lo, hi;
};

// 1 つの軸の、中心線まわりの帯
struct Axis {
    int center, light;
    int width(int weight) const { return weight == 2 ? light * 2 + 1 : light; }
    Span band(int weight) const {  // 単線
        const int w = width(weight), lo = center - w / 2;
        return {lo, lo + w};
    }
    Span strip(int side) const {  // 二重線の片方。side 0 が左か上
        const int lo = center - light * 3 / 2 + side * light * 2;
        return {lo, lo + light};
    }
};

struct Painter {
    ID2D1RenderTarget& rt;
    ID2D1SolidColorBrush* brush;
    RECT cell;
    void fill(int l, int t, int r, int b) const {
        if (r <= l || b <= t) return;
        rt.FillRectangle(D2D1::RectF(static_cast<float>(cell.left + l), static_cast<float>(cell.top + t),
                                     static_cast<float>(cell.left + r), static_cast<float>(cell.top + b)),
                         brush);
    }
    // along: 腕が伸びる向き、across: それと直角の向き
    void bar(bool horizontal, Span along, Span across) const {
        if (horizontal) fill(along.lo, across.lo, along.hi, across.hi);
        else fill(across.lo, along.lo, across.hi, along.hi);
    }
};

// 1 本の腕。toward: 0 なら左か上から中心へ、1 なら中心から右か下へ
// side[0] / side[1] は直角の腕 (左か上 / 右か下)
void drawArm(const Painter& p, bool horizontal, int toward, int weight, int opposite, const int (&side)[2], int length,
             const Axis& along, const Axis& across) {
    auto reach = [&](Span s) { return toward == 0 ? Span{0, s.hi} : Span{s.lo, length}; };
    const Span nearStrip = along.strip(toward), farStrip = along.strip(1 - toward);
    const int single = std::max(side[0] == 3 ? 0 : side[0], side[1] == 3 ? 0 : side[1]);
    const Span plain = single ? along.band(single) : Span{along.center, along.center};
    if (weight == 3) {
        for (int s = 0; s < 2; ++s) {
            const Span end = side[s] == 3 ? nearStrip : side[1 - s] == 3 ? farStrip : plain;
            p.bar(horizontal, reach(end), across.strip(s));
        }
        return;
    }
    const bool both = side[0] == 3 && side[1] == 3;
    const Span end = both && !opposite ? nearStrip : side[0] == 3 || side[1] == 3 ? farStrip : plain;
    p.bar(horizontal, reach(end), across.band(weight));
}

void dashes(const Painter& p, bool horizontal, int count, int length, Span across) {
    for (int i = 0; i < count; ++i) {
        const int lo = length * i / count, hi = length * (i + 1) / count;
        const int gap = std::max(1, (hi - lo) / 3);
        p.bar(horizontal, {lo, hi - gap}, across);
    }
}

void drawBlock(const Painter& p, char32_t c, int w, int h) {
    const int mx = w / 2, my = h / 2;
    auto eighth = [](int size, int n) { return std::max(1, (size * n + 4) / 8); };
    if (c == 0x2580) return p.fill(0, 0, w, my);
    if (c <= 0x2588) return p.fill(0, c == 0x2584 ? my : h - eighth(h, static_cast<int>(c - 0x2580)), w, h);
    if (c <= 0x258F) return p.fill(0, 0, c == 0x258C ? mx : eighth(w, static_cast<int>(0x2590 - c)), h);
    if (c == 0x2590) return p.fill(mx, 0, w, h);
    if (c <= 0x2593) {  // 網掛け
        const float old = p.brush->GetOpacity();
        p.brush->SetOpacity(old * 0.25f * static_cast<float>(c - 0x2590));
        p.fill(0, 0, w, h);
        p.brush->SetOpacity(old);
        return;
    }
    if (c == 0x2594) return p.fill(0, 0, w, eighth(h, 1));
    if (c == 0x2595) return p.fill(w - eighth(w, 1), 0, w, h);
    // 4 分割。1 左上、2 右上、4 左下、8 右下
    constexpr int kQuad[] = {4, 8, 1, 1 | 4 | 8, 1 | 8, 1 | 2 | 4, 1 | 2 | 8, 2, 2 | 4, 2 | 4 | 8};
    const int q = kQuad[c - 0x2596];
    if (q & 1) p.fill(0, 0, mx, my);
    if (q & 2) p.fill(mx, 0, w, my);
    if (q & 4) p.fill(0, my, mx, h);
    if (q & 8) p.fill(mx, my, w, h);
}

}  // namespace

void drawBoxGlyph(ID2D1RenderTarget& rt, ID2D1SolidColorBrush* brush, char32_t c, const RECT& cell, int light) {
    const Painter p{rt, brush, cell};
    const int w = cell.right - cell.left, h = cell.bottom - cell.top;
    if (c >= 0x2580) return drawBlock(p, c, w, h);
    const Axis x{w / 2, light}, y{h / 2, light};

    const bool dash3 = c >= 0x2504 && c <= 0x2507, dash4 = c >= 0x2508 && c <= 0x250B, dash2 = c >= 0x254C && c <= 0x254F;
    if (dash2 || dash3 || dash4) {
        const bool horizontal = (c & 2) == 0;  // 4 つとも「横細、横太、縦細、縦太」の順
        const int weight = (c & 1) ? 2 : 1;
        dashes(p, horizontal, dash2 ? 2 : dash3 ? 3 : 4, horizontal ? w : h, (horizontal ? y : x).band(weight));
        return;
    }
    if (c >= 0x2571 && c <= 0x2573) {
        const auto l = static_cast<float>(cell.left), r = static_cast<float>(cell.right);
        const auto t = static_cast<float>(cell.top), b = static_cast<float>(cell.bottom);
        const auto mode = rt.GetAntialiasMode();
        rt.SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        if (c != 0x2572) rt.DrawLine({l, b}, {r, t}, brush, static_cast<float>(light));
        if (c != 0x2571) rt.DrawLine({l, t}, {r, b}, brush, static_cast<float>(light));
        rt.SetAntialiasMode(mode);
        return;
    }
    const char* a = kArms[c - 0x2500];
    const int left = a[0] - '0', up = a[1] - '0', right = a[2] - '0', down = a[3] - '0';
    const int vertical[2] = {up, down}, horizontal[2] = {left, right};
    if (left) drawArm(p, true, 0, left, right, vertical, w, x, y);
    if (right) drawArm(p, true, 1, right, left, vertical, w, x, y);
    if (up) drawArm(p, false, 0, up, down, horizontal, h, y, x);
    if (down) drawArm(p, false, 1, down, up, horizontal, h, y, x);
}

}  // namespace terminal
