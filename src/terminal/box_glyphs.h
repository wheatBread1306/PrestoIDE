// 罫線 (U+2500-257F) とブロック (U+2580-259F) をフォントを使わずに描く。隣のセルと隙間なくつながる。private
#pragma once
#include <windows.h>

#include <d2d1.h>

namespace terminal {

constexpr bool isBoxGlyph(char32_t c) { return c >= 0x2500 && c <= 0x259F; }

// cell はピクセル。線の太さは light (細い線)。対象は ALIASED になっていること
void drawBoxGlyph(ID2D1RenderTarget& rt, ID2D1SolidColorBrush* brush, char32_t c, const RECT& cell, int light);

}  // namespace terminal
