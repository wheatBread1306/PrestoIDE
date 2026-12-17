// src/ui の中だけで使う。D2D / DirectWrite の持ち主と Canvas の実体
#pragma once
#include <d2d1.h>
#include <dwrite_3.h>
#include <wrl/client.h>

#include <map>
#include <string>
#include <unordered_map>

#include "ui/canvas.h"

namespace ui {

// 太く明るくする範囲 (UTF-8 のバイト位置)。start < 0 なら無し
struct StrongRange {
    int start = -1, end = -1;
};

// プロセスで 1 つ。UI スレッドだけで使う。終了時の破棄の順番に悩まないよう、解放しない
class Graphics {
public:
    static Graphics& get();
    ID2D1Factory* d2d() const { return d2d_.Get(); }
    // 1 行の並び。測るときと描くとき、描き直すときに同じものを使えるよう覚えておく (並べるのが描画で一番重い)
    static constexpr float unlimited = 1e6f, lineBox = 100;  // 並べるときの箱。文字は縦の中央に置く
    struct Line {
        Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
        float width = 0;          // 自然な幅
        float limit = unlimited;  // 今 layout に入っている最大の幅
        D2D1_DRAW_TEXT_OPTIONS options = D2D1_DRAW_TEXT_OPTIONS_NONE;
    };
    Line& line(std::string_view utf8, Font font);  // 次に line を呼ぶまで有効
    Microsoft::WRL::ComPtr<IDWriteTextLayout> paragraph(std::string_view utf8, Font font, float width, StrongRange strong = {});
    IDWriteTextFormat* iconFormat(float size);
    IDWriteTextFormat* fileIconFormat(float size);  // 最初の描画まで遅延読み込み。失敗したら nullptr
    ID2D1StrokeStyle* roundStroke();

private:
    Graphics();
    void loadFileIconFont();
    Microsoft::WRL::ComPtr<ID2D1Factory> d2d_;
    Microsoft::WRL::ComPtr<ID2D1StrokeStyle> roundStroke_;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwrite_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> formats_[5];
    Microsoft::WRL::ComPtr<IDWriteInlineObject> ellipsis_[5];
    std::unordered_map<std::string, Line> lines_;
    std::map<float, Microsoft::WRL::ComPtr<IDWriteTextFormat>> icons_;
    std::map<float, Microsoft::WRL::ComPtr<IDWriteTextFormat>> fileIcons_;
    Microsoft::WRL::ComPtr<IDWriteInMemoryFontFileLoader> fileIconLoader_;
    Microsoft::WRL::ComPtr<IDWriteFontCollection1> fileIconCollection_;
    std::wstring fileIconFamily_;
    bool fileIconTried_ = false;
    const wchar_t* iconFont_ = L"Segoe MDL2 Assets";
};

// target に描く Canvas。BeginDraw / EndDraw は呼ぶ側
class TargetCanvas : public Canvas {
public:
    TargetCanvas(ID2D1RenderTarget* target, ID2D1SolidColorBrush* brush, float scale) : target_(target), brush_(brush), scale_(scale) {}
    void fill(const Rect& r, Color c, float radius) override;
    void frame(const Rect& r, Color c, float radius, float width) override;
    void line(float x1, float y1, float x2, float y2, Color c, float width) override;
    void arc(float cx, float cy, float radius, float startDeg, float sweepDeg, Color c, float width) override;
    void circle(float cx, float cy, float radius, Color c) override;
    void ring(float cx, float cy, float radius, Color c, float width) override;
    void curve(float x1, float y1, float cx1, float cy1, float cx2, float cy2, float x2, float y2, Color c, float width) override;
    void text(std::string_view utf8, const Rect& r, Color c, Font font, Align align) override;
    float paragraph(std::string_view utf8, const Rect& r, Color c, Font font) override;
    void icon(Icon i, const Rect& r, Color c, float size) override;
    void fileIcon(FileKind kind, const Rect& r, Color c, float size) override;
    void pushClip(const Rect& r) override;
    void popClip() override;
    void strongParagraph(std::string_view utf8, const Rect& r, Color c, Color strongColor, Font font, StrongRange strong);

private:
    ID2D1SolidColorBrush* use(Color c);
    float snap(float dip) const;  // 線と面の端をピクセルの境目に合わせる
    D2D1_RECT_F snapped(const Rect& r) const;

    ID2D1RenderTarget* target_;
    ID2D1SolidColorBrush* brush_;
    float scale_;
};

float measureStrongParagraph(std::string_view utf8, float maxWidth, Font font, StrongRange strong, float& usedWidth);  // 高さを返す

}  // namespace ui
