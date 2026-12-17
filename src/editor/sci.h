// Scintilla のウィンドウの共通設定。編集画面とアセンブリ画面の両方で使う
#pragma once
#include <windows.h>

#include "editor/file_text.h"

namespace editor {

// ウィンドウクラスの登録は中で 1 回だけ。描画は GDI (SC_TECHNOLOGY_DEFAULT。area-U.md の実測)、文字は UTF-8、暗いスクロールバーつき
HWND createSci(HWND parent);
inline LRESULT sci(HWND h, UINT msg, WPARAM w = 0, LPARAM l = 0) { return SendMessageW(h, msg, w, l); }
// lexer を作って今の文書につけ、theme の色で STYLE_* とキーワードを設定する
void applyLanguage(HWND h, Language lang);

}  // namespace editor
