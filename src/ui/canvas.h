// Direct2D / DirectWrite の薄い包み。座標はすべて DIP。
// 描画先は必ず D2D1_RENDER_TARGET_TYPE_SOFTWARE で作る (GPU を使うとそれだけで約 50MB 増えるため。area-U.md の実測)
#pragma once
#include <windows.h>

#include <string_view>

#include "ui/file_kind.h"
#include "ui/theme.h"

namespace ui {

struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
    bool contains(float px, float py) const { return px >= x && py >= y && px < x + w && py < y + h; }
    Rect inset(float dx, float dy) const { return {x + dx, y + dy, w - 2 * dx, h - 2 * dy}; }
};

enum class Font { Ui, UiBold, UiSmall, Title, Code };
enum class Align { Left, Center, Right };

class Canvas {
public:
    virtual ~Canvas() = default;
    virtual void fill(const Rect& r, Color c, float radius = 0) = 0;
    virtual void frame(const Rect& r, Color c, float radius = 0, float width = 1) = 0;
    virtual void line(float x1, float y1, float x2, float y2, Color c, float width = 1) = 0;
    // 中心 (cx, cy)、半径 radius の円弧。角度は度 (右が 0、時計回り)
    virtual void arc(float cx, float cy, float radius, float startDeg, float sweepDeg, Color c, float width = 1) = 0;
    virtual void circle(float cx, float cy, float radius, Color c) = 0;
    virtual void ring(float cx, float cy, float radius, Color c, float width = 1.5f) = 0;
    virtual void curve(float x1, float y1, float cx1, float cy1, float cx2, float cy2, float x2, float y2, Color c, float width = 1.5f) = 0;
    // 1 行。上下は中央。入らない分は「…」で省略
    virtual void text(std::string_view utf8, const Rect& r, Color c, Font font = Font::Ui, Align align = Align::Left) = 0;
    // 折り返しあり。使った高さを返す
    virtual float paragraph(std::string_view utf8, const Rect& r, Color c, Font font = Font::Ui) = 0;
    virtual void icon(Icon i, const Rect& r, Color c, float size = 14) = 0;
    virtual void fileIcon(FileKind kind, const Rect& r, Color c, float size = 16) = 0;
    virtual void pushClip(const Rect& r) = 0;
    virtual void popClip() = 0;
};

// 描かずに測る
float measureText(std::string_view utf8, Font font = Font::Ui);
float measureParagraph(std::string_view utf8, float width, Font font = Font::Ui);

}  // namespace ui
