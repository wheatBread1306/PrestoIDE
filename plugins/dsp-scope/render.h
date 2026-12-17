// DSP スコープの描画の土台 (Direct2D / DirectWrite)。ウィンドウへ直接描かず、メモリ上のバッファへ描いてから転送する。
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace scope {

using Microsoft::WRL::ComPtr;

inline float F(double v) { return static_cast<float>(v); }
inline float F(int v) { return static_cast<float>(v); }

// ---- 配色: IDE 本体 (src/ui/theme.h) の値にそろえる。タブの中で別のアプリに見えないように ----
namespace col {
constexpr uint32_t bg = 0x1E1F22;           // theme::editorBg
constexpr uint32_t bgDeep = 0x191A1C;       // グラフの面 (面より一段沈める)
constexpr uint32_t strip = 0x2B2D30;        // theme::panelBg (タブの帯、パラメーターの欄、状態の行)
constexpr uint32_t border = 0x393B40;       // theme::border
constexpr uint32_t grid = 0x2A2C30;         // グラフの格子
constexpr uint32_t zero = 0x4B4E54;         // 0 dB や 0° の線
constexpr uint32_t text = 0xDFE1E5;         // theme::text
constexpr uint32_t muted = 0x9DA0A8;        // 補助の文字 (panelBg の上でも 4.5:1 以上)
constexpr uint32_t faint = 0x5A5D63;        // theme::textDisabled
constexpr uint32_t button = 0x393B40;       // 押せる部品の面
constexpr uint32_t buttonHover = 0x43454A;  // theme::selectionInactive
constexpr uint32_t selected = 0x2E436E;     // theme::selection (選んでいる切り替え、入っている状態)
constexpr uint32_t accent = 0x3574F0;       // theme::accent (選んだタブの下線、つまみ、開いているコンボの枠)
constexpr uint32_t error = 0xF75464;        // theme::error
constexpr uint32_t warn = 0xF2C55C;         // theme::warning
constexpr uint32_t pass = 0x5FAD65;         // theme::ok
// 系列の色
constexpr uint32_t left = 0x4DA3FF;    // L
constexpr uint32_t right = 0xFF9F45;   // R
constexpr uint32_t mid = 0x5CD6A9;     // Mid
constexpr uint32_t side = 0xE07BFF;    // Side
}  // namespace col

// ---- メモリ上の描画バッファ (ID2D1DCRenderTarget + BitBlt) ----
class BackBuffer {
public:
    BackBuffer() = default;
    ~BackBuffer() { reset(); }
    BackBuffer(const BackBuffer&) = delete;
    BackBuffer& operator=(const BackBuffer&) = delete;

    HDC prepare(int w, int h) {
        if (w <= 0 || h <= 0) return nullptr;
        if (dc_ && w <= width_ && h <= height_) return dc_;
        const int newW = std::max(w, width_);
        const int newH = std::max(h, height_);
        reset();
        dc_ = CreateCompatibleDC(nullptr);
        if (!dc_) return nullptr;
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = newW;
        info.bmiHeader.biHeight = -newH;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        void* bits = nullptr;
        bitmap_ = CreateDIBSection(dc_, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!bitmap_) {
            reset();
            return nullptr;
        }
        old_ = SelectObject(dc_, bitmap_);
        width_ = newW;
        height_ = newH;
        return dc_;
    }

    void reset() {
        if (old_) SelectObject(dc_, old_);
        if (bitmap_) DeleteObject(bitmap_);
        if (dc_) DeleteDC(dc_);
        dc_ = nullptr;
        bitmap_ = nullptr;
        old_ = nullptr;
        width_ = 0;
        height_ = 0;
    }

private:
    HDC dc_ = nullptr;
    HBITMAP bitmap_ = nullptr;
    HGDIOBJ old_ = nullptr;
    int width_ = 0;
    int height_ = 0;
};

using Segments = std::vector<std::vector<D2D1_POINT_2F>>;

// 描画の道具。ブラシは 1 つを色替えして使う
class Renderer {
public:
    ComPtr<ID2D1Factory> d2d;
    ComPtr<IDWriteFactory> dwrite;
    ComPtr<ID2D1DCRenderTarget> rt;
    ComPtr<ID2D1SolidColorBrush> brush;
    ComPtr<ID2D1StrokeStyle> dashStyle;

    // 文字は IDE 本体と同じ (Segoe UI 13px。日本語は DirectWrite の代替の Yu Gothic UI)
    ComPtr<IDWriteTextFormat> body, bodyC, bodyR, bodyBold, bodyWrap, sm, smR, smC, smWrap, mono, guide;
    float scale = 1.0f;
    float fontScale = 0.0f;  // フォントを作ったときの拡大率

    bool ensure(float dpiScale) {
        scale = dpiScale;
        if (!d2d && FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.GetAddressOf()))) return false;
        if (!dwrite && FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                                  reinterpret_cast<IUnknown**>(dwrite.GetAddressOf()))))
            return false;
        if (fontScale != dpiScale || !body) {
            makeFonts();
            fontScale = dpiScale;
        }
        if (!dashStyle) {
            const D2D1_STROKE_STYLE_PROPERTIES sp = D2D1::StrokeStyleProperties(
                D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, D2D1_LINE_JOIN_ROUND, 10.0f,
                D2D1_DASH_STYLE_CUSTOM, 0.0f);
            const float dashes[2] = {5.0f, 3.5f};
            d2d->CreateStrokeStyle(sp, dashes, 2, dashStyle.GetAddressOf());
        }
        if (!rt) {
            const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
                D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
                96.0f, 96.0f, D2D1_RENDER_TARGET_USAGE_NONE, D2D1_FEATURE_LEVEL_DEFAULT);
            if (FAILED(d2d->CreateDCRenderTarget(&props, rt.GetAddressOf()))) return false;
            rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
            if (FAILED(rt->CreateSolidColorBrush(D2D1::ColorF(0xFFFFFF, 1.0f), brush.GetAddressOf()))) {
                resetTarget();
                return false;
            }
        }
        return body && bodyC && bodyR && bodyBold && bodyWrap && sm && smR && smC && smWrap && mono && guide;
    }

    void resetTarget() {
        brush.Reset();
        rt.Reset();
    }

    // ---- 図形 ----
    void setColor(uint32_t rgb, float alpha = 1.0f) { brush->SetColor(D2D1::ColorF(rgb, alpha)); }

    void fill(const D2D1_RECT_F& r, uint32_t rgb, float alpha = 1.0f) {
        setColor(rgb, alpha);
        rt->FillRectangle(r, brush.Get());
    }
    void fillRound(const D2D1_RECT_F& r, float radius, uint32_t rgb, float alpha = 1.0f) {
        setColor(rgb, alpha);
        rt->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), brush.Get());
    }
    void frame(const D2D1_RECT_F& r, uint32_t rgb, float w = 1.0f, float alpha = 1.0f) {
        setColor(rgb, alpha);
        const float h = w * 0.5f;
        rt->DrawRectangle(D2D1::RectF(r.left + h, r.top + h, r.right - h, r.bottom - h), brush.Get(), w);
    }
    void frameRound(const D2D1_RECT_F& r, float radius, uint32_t rgb, float w = 1.0f) {
        setColor(rgb);
        const float h = w * 0.5f;
        rt->DrawRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(r.left + h, r.top + h, r.right - h, r.bottom - h), radius, radius),
            brush.Get(), w);
    }
    void line(D2D1_POINT_2F a, D2D1_POINT_2F b, uint32_t rgb, float w = 1.0f, float alpha = 1.0f, bool dashed = false) {
        setColor(rgb, alpha);
        rt->DrawLine(a, b, brush.Get(), w, dashed ? dashStyle.Get() : nullptr);
    }
    void circle(D2D1_POINT_2F c, float radius, uint32_t rgb, bool filled = true, float w = 1.0f) {
        setColor(rgb);
        const D2D1_ELLIPSE e = D2D1::Ellipse(c, radius, radius);
        if (filled)
            rt->FillEllipse(e, brush.Get());
        else
            rt->DrawEllipse(e, brush.Get(), w);
    }

    // 折れ線 (区間ごとに別の図形)
    void path(const Segments& segs, uint32_t rgb, float w, float alpha = 1.0f, bool dashed = false) {
        ComPtr<ID2D1PathGeometry> geo;
        if (FAILED(d2d->CreatePathGeometry(geo.GetAddressOf()))) return;
        ComPtr<ID2D1GeometrySink> sink;
        if (FAILED(geo->Open(sink.GetAddressOf()))) return;
        bool any = false;
        for (const auto& seg : segs) {
            if (seg.size() < 2) continue;
            sink->BeginFigure(seg[0], D2D1_FIGURE_BEGIN_HOLLOW);
            for (size_t i = 1; i < seg.size(); ++i) sink->AddLine(seg[i]);
            sink->EndFigure(D2D1_FIGURE_END_OPEN);
            any = true;
        }
        sink->Close();
        if (!any) return;
        setColor(rgb, alpha);
        rt->DrawGeometry(geo.Get(), brush.Get(), w, dashed ? dashStyle.Get() : nullptr);
    }

    // ---- 文字 ----
    void text(IDWriteTextFormat* fmt, const std::wstring& s, const D2D1_RECT_F& r, uint32_t rgb, float alpha = 1.0f) {
        if (s.empty() || !fmt) return;
        setColor(rgb, alpha);
        rt->DrawText(s.c_str(), static_cast<UINT32>(s.size()), fmt, r, brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }

    float textWidth(IDWriteTextFormat* fmt, const std::wstring& s) {
        if (s.empty() || !fmt) return 0.0f;
        ComPtr<IDWriteTextLayout> layout;
        if (FAILED(dwrite->CreateTextLayout(s.c_str(), static_cast<UINT32>(s.size()), fmt, 4000.0f, 100.0f,
                                            layout.GetAddressOf())))
            return 0.0f;
        DWRITE_TEXT_METRICS m{};
        layout->GetMetrics(&m);
        return m.widthIncludingTrailingWhitespace;
    }

    float textHeight(IDWriteTextFormat* fmt, const std::wstring& s, float maxWidth) {
        if (s.empty() || !fmt || maxWidth <= 1.0f) return 0.0f;
        ComPtr<IDWriteTextLayout> layout;
        if (FAILED(dwrite->CreateTextLayout(s.c_str(), static_cast<UINT32>(s.size()), fmt, maxWidth, 2000.0f,
                                            layout.GetAddressOf())))
            return 0.0f;
        DWRITE_TEXT_METRICS m{};
        layout->GetMetrics(&m);
        return m.height;
    }

    // ---- 線で描く印 (文字の記号を印の代わりにしない。線の太さは 1.5 にそろえる) ----
    enum class Icon { Up, Down, Plus, Minus, Check, Play, Stop };
    void icon(Icon kind, D2D1_POINT_2F c, uint32_t rgb, float alpha = 1.0f) {
        const float u = 4.0f * scale;  // 印の半分の大きさ
        const float w = 1.5f * scale;
        auto ln = [&](float x0, float y0, float x1, float y1) {
            line(D2D1::Point2F(c.x + x0, c.y + y0), D2D1::Point2F(c.x + x1, c.y + y1), rgb, w, alpha);
        };
        switch (kind) {
            case Icon::Up: ln(-u, u * 0.5f, 0, -u * 0.5f); ln(0, -u * 0.5f, u, u * 0.5f); break;
            case Icon::Down: ln(-u, -u * 0.5f, 0, u * 0.5f); ln(0, u * 0.5f, u, -u * 0.5f); break;
            case Icon::Plus: ln(-u, 0, u, 0); ln(0, -u, 0, u); break;
            case Icon::Minus: ln(-u, 0, u, 0); break;
            case Icon::Check: ln(-u * 0.9f, 0, -u * 0.25f, u * 0.65f); ln(-u * 0.25f, u * 0.65f, u * 0.95f, -u * 0.7f); break;
            case Icon::Play: {
                ComPtr<ID2D1PathGeometry> geo;
                ComPtr<ID2D1GeometrySink> sink;
                if (FAILED(d2d->CreatePathGeometry(geo.GetAddressOf())) || FAILED(geo->Open(sink.GetAddressOf()))) break;
                sink->BeginFigure(D2D1::Point2F(c.x - u * 0.6f, c.y - u), D2D1_FIGURE_BEGIN_FILLED);
                sink->AddLine(D2D1::Point2F(c.x + u * 0.9f, c.y));
                sink->AddLine(D2D1::Point2F(c.x - u * 0.6f, c.y + u));
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                sink->Close();
                setColor(rgb, alpha);
                rt->FillGeometry(geo.Get(), brush.Get());
                break;
            }
            case Icon::Stop: fillRound(D2D1::RectF(c.x - u * 0.8f, c.y - u * 0.8f, c.x + u * 0.8f, c.y + u * 0.8f), 1.0f * scale, rgb, alpha); break;
        }
    }

private:
    bool hasFamily(const wchar_t* family) {
        ComPtr<IDWriteFontCollection> fonts;
        if (FAILED(dwrite->GetSystemFontCollection(fonts.GetAddressOf(), FALSE))) return false;
        UINT32 index = 0;
        BOOL exists = FALSE;
        return SUCCEEDED(fonts->FindFamilyName(family, &index, &exists)) && exists;
    }

    void makeFonts() {
        auto make = [&](ComPtr<IDWriteTextFormat>& out, const wchar_t* family, DWRITE_FONT_WEIGHT weight, float px,
                        DWRITE_TEXT_ALIGNMENT align, DWRITE_PARAGRAPH_ALIGNMENT para) {
            out.Reset();
            if (SUCCEEDED(dwrite->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                                                   DWRITE_FONT_STRETCH_NORMAL, px * scale, L"ja-jp",
                                                   out.GetAddressOf()))) {
                out->SetTextAlignment(align);
                out->SetParagraphAlignment(para);
                out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            }
        };
        const auto L = DWRITE_TEXT_ALIGNMENT_LEADING;
        const auto C = DWRITE_TEXT_ALIGNMENT_CENTER;
        const auto R = DWRITE_TEXT_ALIGNMENT_TRAILING;
        const auto M = DWRITE_PARAGRAPH_ALIGNMENT_CENTER;
        const auto N = DWRITE_FONT_WEIGHT_NORMAL;
        const wchar_t* ui = L"Segoe UI";  // theme::uiFont
        const wchar_t* code = hasFamily(L"Cascadia Mono") ? L"Cascadia Mono" : L"Consolas";  // theme::codeFont
        make(body, ui, N, 13.0f, L, M);
        make(bodyC, ui, N, 13.0f, C, M);
        make(bodyR, ui, N, 13.0f, R, M);
        make(bodyBold, ui, DWRITE_FONT_WEIGHT_SEMI_BOLD, 13.0f, L, M);
        make(bodyWrap, ui, N, 13.0f, L, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        if (bodyWrap) bodyWrap->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        make(sm, ui, N, 12.0f, L, M);
        make(smR, ui, N, 12.0f, R, M);
        make(smC, ui, N, 12.0f, C, M);
        make(smWrap, ui, N, 12.0f, L, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        if (smWrap) smWrap->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        make(mono, code, N, 12.5f, L, M);
        make(guide, code, N, 12.5f, L, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        if (guide) guide->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    }
};

}  // namespace scope
