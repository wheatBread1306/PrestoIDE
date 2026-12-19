// 色の数を決まった数までに減らす (中央値分割)。行の背景に使える色の枠が少ないので、近い色を 1 つにまとめる
#pragma once
#include <cstdint>
#include <vector>

namespace editor {

struct Quantized {
    std::vector<uint32_t> palette;  // 0xRRGGBB。maxColors 個まで
    std::vector<int> index;         // 入力の i 番目の色が使う palette の番号
};

// colors (0xRRGGBB、重複あり) を maxColors 色までにまとめる。
// 色の種類が maxColors 以下ならそのまま (色は変わらない)。超えるときは、使われた数を重みにして、近い色を平均する。
// maxColors が 1 未満なら 1 として扱う
Quantized quantizeColors(const std::vector<uint32_t>& colors, int maxColors);

}  // namespace editor
