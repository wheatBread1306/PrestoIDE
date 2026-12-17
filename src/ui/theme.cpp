#include "ui/theme.h"

#include <dwmapi.h>
#include <uxtheme.h>

namespace ui {

void initDarkMode() {
    const HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!ux) return;
    // 名前の無い公開関数。135 = SetPreferredAppMode (2 = ForceDark)、136 = FlushMenuThemes
    const auto setMode = reinterpret_cast<int(WINAPI*)(int)>(reinterpret_cast<void*>(GetProcAddress(ux, MAKEINTRESOURCEA(135))));
    const auto flush = reinterpret_cast<void(WINAPI*)()>(reinterpret_cast<void*>(GetProcAddress(ux, MAKEINTRESOURCEA(136))));
    if (setMode) setMode(2);
    if (flush) flush();
}

void darkTitleBar(HWND top) {
    const BOOL dark = TRUE;
    DwmSetWindowAttribute(top, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
    const COLORREF caption = theme::panelBg.ref();
    DwmSetWindowAttribute(top, 35 /* DWMWA_CAPTION_COLOR (Windows 11) */, &caption, sizeof caption);
}

void darkScrollBars(HWND child) { SetWindowTheme(child, L"DarkMode_Explorer", nullptr); }

}  // namespace ui
