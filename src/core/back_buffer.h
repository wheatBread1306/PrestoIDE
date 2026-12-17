// 描画用のメモリ上の絵。ここに描いてからウィンドウへ写す。
// - ID2D1HwndRenderTarget は、描いた絵が失われて白いまま残ることがある
// - ID2D1DCRenderTarget をウィンドウの DC に直接つなぐと、描くたびに約 9ms 余計にかかる
// 大きくなったときだけ作り直す。作ったスレッドだけで使う
#pragma once

#include <windows.h>

#include <algorithm>

namespace core {

class BackBuffer {
public:
    BackBuffer() = default;
    ~BackBuffer() { reset(); }
    BackBuffer(const BackBuffer&) = delete;
    BackBuffer& operator=(const BackBuffer&) = delete;

    // 少なくとも w x h の絵が選ばれた DC。作れなければ nullptr。中身は前のまま残っている
    HDC prepare(int w, int h) {
        if (dc_ && w <= width_ && h <= height_) return dc_;
        const int newWidth = std::max(w, width_), newHeight = std::max(h, height_);
        reset();
        dc_ = CreateCompatibleDC(nullptr);
        if (!dc_) return nullptr;
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof info.bmiHeader;
        info.bmiHeader.biWidth = newWidth;
        info.bmiHeader.biHeight = -newHeight;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        void* bits = nullptr;
        bitmap_ = CreateDIBSection(dc_, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!bitmap_) {
            reset();
            return nullptr;
        }
        old_ = SelectObject(dc_, bitmap_);
        width_ = newWidth;
        height_ = newHeight;
        return dc_;
    }

    void reset() {
        if (old_) SelectObject(dc_, old_);
        if (bitmap_) DeleteObject(bitmap_);
        if (dc_) DeleteDC(dc_);
        dc_ = nullptr;
        bitmap_ = nullptr;
        old_ = nullptr;
        width_ = height_ = 0;
    }

private:
    HDC dc_ = nullptr;
    HBITMAP bitmap_ = nullptr;
    HGDIOBJ old_ = nullptr;
    int width_ = 0, height_ = 0;
};

}  // namespace core
