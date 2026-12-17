// 画面を Direct2D / DirectWrite で描く。ウィンドウの操作は知らない。座標はすべてピクセル (対象の DPI は 96 固定)。private
#pragma once
#include <windows.h>

#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <array>
#include <string>
#include <unordered_map>
#include <vector>

#include "terminal/screen.h"
#include "terminal/terminal_view.h"

namespace terminal {

// IME の未確定文字 1 つ。位置は Screen の行番号
struct PreeditGlyph {
    std::wstring text;
    TextPos pos;
    int width = 1;
    bool target = false;  // 変換対象の文節
};

// 1 回の描画に必要なもの
struct Frame {
    const Screen* screen = nullptr;
    int top = 0;  // 一番上に見えている行番号
    SIZE client{};
    bool focused = false;
    bool cursorOn = true;                     // 点滅の表示側
    TextPos selectionFrom, selectionTo;       // 同じなら選択なし
    TextPos linkFrom, linkTo;                 // 下線を引くリンク。同じならなし
    const std::vector<PreeditGlyph>* preedit = nullptr;  // 空か nullptr ならなし
    TextPos preeditCaret;
};

class Renderer {
public:
    Renderer(const Theme& theme, UINT dpi);  // 失敗したら例外
    void setDpi(UINT dpi);

    int cellWidth() const { return cellW_; }
    int cellHeight() const { return cellH_; }
    int padX() const { return padX_; }
    int padY() const { return padY_; }
    int scrollbarWidth() const { return barW_; }

    // dirty にかかる行を、幅いっぱい描き直す。BeginDraw / EndDraw は呼び出し側
    void paint(ID2D1RenderTarget& rt, const Frame& f, const RECT& dirty);

private:
    struct Style {
        bool bold = false, italic = false;
        bool operator==(const Style&) const = default;
        int index() const { return (bold ? 1 : 0) + (italic ? 2 : 0); }
    };
    struct Layout {
        Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
        float width = 0, baseline = 0;
    };
    struct Look {  // 反転と薄い字を解決した後の色
        COLORREF fg, bg;
    };

    COLORREF resolve(const Color& c, COLORREF fallback) const;
    Look look(const Cell& c) const;
    UINT16 glyph(int face, char32_t c);
    const Layout& layout(const std::wstring& text, Style s);

    void setColor(COLORREF c);
    void fill(int l, int t, int r, int b, COLORREF c);
    void paintRow(const Frame& f, int line, int y);
    void paintCursor(const Frame& f, const std::vector<Cell>& cells, int y);
    void paintPreedit(const Frame& f, int line, int y);
    void paintScrollbar(const Frame& f);
    void paintUnderline(const Cell& c, int x, int y, int width);
    void drawText(const Cell& c, int x, int y, COLORREF color);  // 1 セル。まとめ描きに入れないもの
    void drawLayout(const std::wstring& text, Style s, int x, int y, int width, COLORREF color);
    void flushRun();

    Theme theme_;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwrite_;
    std::array<Microsoft::WRL::ComPtr<IDWriteFontFace>, 4> faces_;
    std::array<Microsoft::WRL::ComPtr<IDWriteTextFormat>, 4> formats_;
    std::array<std::vector<int>, 4> glyphs_;  // よく使う範囲の字形番号。-1 は未確認
    std::wstring family_;
    std::unordered_map<std::wstring, Layout> layouts_;
    float fontPx_ = 0;
    int cellW_ = 1, cellH_ = 1, baseline_ = 0, underlineY_ = 0, strikeY_ = 0, line_ = 1, padX_ = 0, padY_ = 0, barW_ = 0;

    // 描いている間だけ有効
    ID2D1RenderTarget* rt_ = nullptr;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
    std::vector<Cell> cells_;
    struct {
        std::vector<UINT16> glyphs;
        std::vector<float> advances;
        int x = 0, y = 0, next = 0;
        int face = 0;
        COLORREF color = 0;
    } run_;
};

}  // namespace terminal
