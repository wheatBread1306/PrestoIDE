#include "app/warmup.h"

#include <windows.h>

#include <d2d1.h>
#include <d2d1helper.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <string_view>
#include <thread>

#include "ui/theme.h"

namespace app {

namespace {

using Microsoft::WRL::ComPtr;

void drawOnce(HDC dc) {
    ComPtr<ID2D1Factory> d2d;
    ComPtr<IDWriteFactory> dwrite;
    ComPtr<ID2D1DCRenderTarget> target;
    ComPtr<ID2D1SolidColorBrush> brush;
    // ui の factory は UI スレッド専用なので、別に作る。DirectWrite の SHARED は覚えた字形を共有する
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.GetAddressOf()))) return;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(dwrite.GetAddressOf())))) return;
    const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
    const RECT rc{0, 0, 64, 64};
    if (FAILED(d2d->CreateDCRenderTarget(&props, &target)) || FAILED(target->BindDC(dc, &rc))) return;
    if (FAILED(target->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &brush))) return;
    target->BeginDraw();
    const auto text = [&](const wchar_t* font, DWRITE_FONT_WEIGHT weight, std::wstring_view s) {
        ComPtr<IDWriteTextFormat> format;
        if (SUCCEEDED(dwrite->CreateTextFormat(font, nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, ui::theme::uiSize, L"ja-jp", &format)))
            target->DrawText(s.data(), static_cast<UINT32>(s.size()), format.Get(), D2D1::RectF(0, 0, 64, 64), brush.Get());
    };
    text(ui::theme::uiFont, DWRITE_FONT_WEIGHT_NORMAL, L"Ab 検出…");
    text(ui::theme::uiFont, DWRITE_FONT_WEIGHT_SEMI_BOLD, L"Ab");
    text(L"Segoe Fluent Icons", DWRITE_FONT_WEIGHT_NORMAL, L"\xE768");
    target->EndDraw();
}

}  // namespace

void warmUpDrawing() {
    std::thread([] {
        const HDC screen = GetDC(nullptr);
        const HDC dc = CreateCompatibleDC(screen);
        const HBITMAP bitmap = CreateCompatibleBitmap(screen, 64, 64);
        const HGDIOBJ old = SelectObject(dc, bitmap);
        drawOnce(dc);
        SelectObject(dc, old);
        DeleteObject(bitmap);
        DeleteDC(dc);
        ReleaseDC(nullptr, screen);
    }).detach();
}

}  // namespace app
