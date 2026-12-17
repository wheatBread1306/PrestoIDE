// ファイルの種類ごとのアイコン (Seti UI) と色。利用者が種類ごとに色を変えられる
#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include "ui/theme.h"

namespace ui {

enum class FileKind : unsigned char {
    None = 0,
    Cpp,
    CppHeader,
    C,
    Cmake,
    Markdown,
    Json,
    Python,
    Js,
    Ts,
    Html,
    Css,
    Shell,
    Image,
    Audio,
    Git,
    Text,
    Other,
    Count,
};

struct FileKindInfo {
    const char* id = "other";          // state.json のキー
    const char* label = "";            // 表示名
    wchar_t glyph = 0xE023;            // Seti UI フォントのコードポイント
    const char* fallback = "·";        // フォントを読めないときの代わりの短い文字
    Color defaultColor = theme::kindOther;
};

// ファイル名 (またはパス) から種類を決める。大文字小文字は区別しない
FileKind fileKindOf(std::string_view fileName);
inline FileKind fileKindOf(const char* fileName) { return fileKindOf(std::string_view(fileName)); }
inline FileKind fileKindOf(const std::string& fileName) { return fileKindOf(std::string_view(fileName)); }
FileKind fileKindOf(const std::filesystem::path& path);

FileKindInfo fileKindInfo(FileKind kind);
std::optional<FileKind> fileKindFromId(std::string_view id);

// 現在の色 (変更されていればその色、なければ既定の色)
Color fileKindColor(FileKind kind);
bool hasCustomFileKindColor(FileKind kind);
void setCustomFileKindColor(FileKind kind, Color color);
void resetCustomFileKindColor(FileKind kind);
void clearCustomFileKindColors();

// "#rrggbb" 形式の相互変換
std::optional<Color> parseHexColor(std::string_view hex);
std::string formatHexColor(Color c);

}  // namespace ui
