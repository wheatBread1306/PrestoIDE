// 画面全体の色・寸法・文字。ここ以外に色の値を書かない
#pragma once
#include <windows.h>

#include <cstdint>

namespace ui {

struct Color {
    uint32_t rgb = 0;  // 0xRRGGBB
    float alpha = 1.0f;
    constexpr COLORREF ref() const { return RGB((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255); }  // GDI と Scintilla 用
    constexpr bool operator==(const Color&) const = default;
};

namespace theme {
// 面
inline constexpr Color editorBg{0x1E1F22}, panelBg{0x2B2D30}, panelTabActive{0x34363A}, popupBg{0x2B2D30}, border{0x393B40}, hover{0x393B40};
inline constexpr Color selection{0x2E436E}, selectionInactive{0x43454A}, accent{0x3574F0}, inputBg{0x1E1F22};
inline constexpr Color dropOverlay{0x3574F0, 0.28f}, dropLine{0x3574F0, 0.90f};
inline constexpr Color dropRowBg{0x3574F0, 0.18f}, dropRowBorder{0x3574F0, 0.85f};
// 文字
inline constexpr Color text{0xDFE1E5}, textDim{0x868A91}, textDisabled{0x5A5D63}, link{0x6B9BFA};
inline constexpr Color tabTextInactive{0xA8ACB3}, tabAccentInactive{0x4B4E54};
inline constexpr Color error{0xF75464}, warning{0xF2C55C}, info{0x6B9BFA}, ok{0x5FAD65};
// 編集
inline constexpr Color code{0xBCBEC4}, caret{0xCED0D6}, caretLine{0x26282E}, lineNumber{0x4B5059}, lineNumberActive{0xA1A3AB};
inline constexpr Color keyword{0xCF8E6D}, string{0x6AAB73}, number{0x2AACB8}, comment{0x7A7E85}, preprocessor{0xB3AE60};
inline constexpr Color function{0x56A8F5}, member{0xC77DBB}, type{0xB5B6E3}, macro{0xB3AE60}, parameter{0xBCBEC4}, nameSpace{0xB5B6E3};
inline constexpr Color braceMatch{0x43454A}, findMatch{0x114957}, occurrenceMatch{0x2C3847};
inline constexpr Color inlayHintText{0x8C9096}, inlayHintBg{0x3A3D42, 0.90f};
// 目印の帯と Git 差分
inline constexpr Color overviewViewport{0xFFFFFF, 0.10f}, overviewViewportHover{0xFFFFFF, 0.16f}, overviewViewportDrag{0xFFFFFF, 0.22f};
inline constexpr Color overviewOccurrence{0x868A91, 0.45f};
inline constexpr Color gitAdded{0x5FAD65}, gitModified{0x56A8F5}, gitDeleted{0xDB5C5C};
// 差分ビューの行背景と余白
inline constexpr Color diffAddedBg{0x24382A}, diffDeletedBg{0x3E2528}, diffModifiedBg{0x263547}, diffFillerBg{0x25262A};
// Git 履歴グラフの列の色と参照の札
inline constexpr Color gitGraph[8] = {{0x56A8F5}, {0x5FAD65}, {0xE07B53}, {0xC77DBB}, {0x2AACB8}, {0xF2C55C}, {0xE06C75}, {0xB589E6}};
inline constexpr Color gitRefHead{0x3574F0}, gitRefLocal{0x2D4A3E}, gitRefRemote{0x2E3F5B}, gitRefTag{0x4A3E24};
inline constexpr Color gitRefLocalText{0x7EC889}, gitRefRemoteText{0x7EB6F5}, gitRefTagText{0xF2C55C};
// ファイルの種類ごとの既定の色
inline constexpr Color kindCpp{0x56A8F5}, kindCppHeader{0xB589E6}, kindC{0x6B9BFA}, kindCmake{0xE06C75};
inline constexpr Color kindMarkdown{0x56B6C2}, kindJson{0xE5C07B}, kindPython{0x4EC9B0}, kindJs{0xF2C55C};
inline constexpr Color kindTs{0x4DA6FF}, kindHtml{0xE07B53}, kindCss{0x61AFEF}, kindShell{0x6AAB73};
inline constexpr Color kindImage{0xC77DBB}, kindAudio{0xE06C75}, kindGit{0xF06A4E}, kindText{0x9DA5B4}, kindOther{0x868A91};
// デバッグ
inline constexpr Color breakpoint{0xDB5C5C}, execLine{0x2D4A7A}, frameLine{0x2F3B34};
// ソースとアセンブリの対応 (隣り合う行が別の色になるよう順に使う)
inline constexpr Color asmTint[8] = {{0x2B3A4A}, {0x3F3328}, {0x2C3D30}, {0x3D2E42}, {0x3B3A26}, {0x25403F}, {0x442E33}, {0x32324C}};
inline constexpr Color asmActive{0x4A5F86};

// 寸法 (DIP)
inline constexpr float toolbarHeight = 40, tabHeight = 34, rowHeight = 24, statusHeight = 26, activityWidth = 44, splitter = 5, pad = 8, overviewWidth = 14;
// 文字 (DIP)。uiFont に無い日本語は DirectWrite の代替 (Yu Gothic UI) に任せる
inline constexpr const wchar_t* uiFont = L"Segoe UI";
inline constexpr float uiSize = 13;
inline constexpr const wchar_t* codeFont = L"Cascadia Mono";  // 無ければ Consolas
inline constexpr float codePt = 11;                           // pt (Scintilla とターミナルで共通)
}  // namespace theme

// Segoe Fluent Icons (無ければ Segoe MDL2 Assets) の文字
enum class Icon : wchar_t {
    None = 0,
    Play = 0xE768, Bug = 0xEBE8, Build = 0xE90F, Stop = 0xE71A, Pause = 0xE769,
    Folder = 0xE8B7, FolderOpen = 0xE838, File = 0xE8A5, Code = 0xE943, Git = 0xE8AB,
    Close = 0xE711, Add = 0xE710, Refresh = 0xE72C, Search = 0xE721, Terminal = 0xE756,
    Menu = 0xE700, Undo = 0xE7A7, Redo = 0xE7A6, Back = 0xE72B, Forward = 0xE72A, Globe = 0xE774,
    ChevronRight = 0xE76C, ChevronDown = 0xE70D, ChevronUp = 0xE70E, More = 0xE712,
    PanelLeft = 0xF001, PanelLeftActive = 0xF002, PanelBottom = 0xF003, PanelBottomActive = 0xF004,
    Agents = 0xF005, Plugin = 0xEA86,
    Error = 0xEA39, Warning = 0xE7BA, Info = 0xE946, Check = 0xE73E,
};

// 起動直後に 1 回。SetPreferredAppMode(ForceDark) でメニューを暗くする (uxtheme の序数 135。無ければ何もしない)
void initDarkMode();
// タイトルバー (DWMWA_USE_IMMERSIVE_DARK_MODE と DWMWA_CAPTION_COLOR)。トップレベルのウィンドウに使う
void darkTitleBar(HWND top);
// 標準コントロールと Scintilla のスクロールバー ("DarkMode_Explorer")
void darkScrollBars(HWND child);

}  // namespace ui
