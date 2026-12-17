// src/ui の中だけで使う小さな共通処理
#pragma once
#include <windows.h>

#include "ui/keys.h"

namespace ui {

KeyChord currentChord(UINT vk);            // 今の修飾キーを足す
bool isModifierKey(UINT vk);               // Ctrl、Shift、Alt だけの押下
void focusNextTab(HWND from, bool back);   // 同じトップレベルの中の、次の WS_TABSTOP のウィンドウへ
void logUiException(const char* where) noexcept;  // catch の中で呼ぶ。OutputDebugString へ出す

}  // namespace ui
