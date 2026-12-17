// sci.cpp の内側。lexer と見た目を別々に付け替えるため (文書を差し替えても lexer は文書に残るが、見た目はウィンドウのもの)
#pragma once
#include "editor/sci.h"
#include "ui/theme.h"

#pragma warning(push, 0)
#include "Scintilla.h"
#pragma warning(pop)

namespace editor {

void applyStyles(HWND h, Language lang);
void attachLexer(HWND h, Language lang);
void attachLexer(HWND h, const LanguageSpec& spec);
void updateInlayHintFontSize(HWND h);
// 0xAABBGGRR。SCI_SETELEMENTCOLOUR 用
inline LPARAM rgba(ui::Color c, unsigned alpha = 255) { return static_cast<LPARAM>(c.ref() | (static_cast<DWORD>(alpha) << 24)); }

}  // namespace editor
