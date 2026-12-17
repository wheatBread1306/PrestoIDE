#include "ui/file_kind.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <initializer_list>

#include "core/i18n.h"
#include "core/text.h"

namespace ui {
namespace {

constexpr size_t kKindCount = static_cast<size_t>(FileKind::Count);

// third_party/seti/seti.less のコードポイント
constexpr std::array<FileKindInfo, kKindCount> kInfo{{
    {"", "", 0, "", theme::kindOther},
    {"cpp", "C++", 0xE01A, "C++", theme::kindCpp},
    {"cpp_header", "", 0xE01A, "H", theme::kindCppHeader},
    {"c", "C", 0xE00C, "C", theme::kindC},
    {"cmake", "CMake", 0xE05F, "CM", theme::kindCmake},
    {"markdown", "Markdown", 0xE060, "MD", theme::kindMarkdown},
    {"json", "JSON", 0xE055, "{}", theme::kindJson},
    {"python", "Python", 0xE07B, "Py", theme::kindPython},
    {"js", "JavaScript", 0xE051, "JS", theme::kindJs},
    {"ts", "TypeScript", 0xE099, "TS", theme::kindTs},
    {"html", "HTML", 0xE048, "<>", theme::kindHtml},
    {"css", "CSS", 0xE01D, "#", theme::kindCss},
    {"shell", "", 0xE089, "$", theme::kindShell},
    {"image", "", 0xE04C, "IM", theme::kindImage},
    {"audio", "", 0xE005, "♪", theme::kindAudio},
    {"git", "Git", 0xE034, "G", theme::kindGit},
    {"text", "", 0xE023, "TX", theme::kindText},
    {"other", "", 0xE023, "·", theme::kindOther},
}};

std::array<std::optional<Color>, kKindCount> gCustomColors{};

std::string lowerAscii(std::string_view s) {
    std::string r;
    r.reserve(s.size());
    for (const char c : s) r.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    return r;
}

bool inList(std::string_view v, std::initializer_list<const char*> list) {
    return std::ranges::any_of(list, [&](const char* x) { return v == x; });
}

size_t indexOf(FileKind kind) {
    const auto idx = static_cast<size_t>(kind);
    return idx < kKindCount ? idx : static_cast<size_t>(FileKind::Other);
}

int hexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

}  // namespace

FileKind fileKindOf(std::string_view fileName) {
    if (const size_t slash = fileName.find_last_of("/\\"); slash != std::string_view::npos) fileName.remove_prefix(slash + 1);
    const std::string name = lowerAscii(fileName);
    if (name.empty()) return FileKind::Other;

    if (name == "cmakelists.txt") return FileKind::Cmake;
    if (inList(name, {".gitignore", ".gitattributes", ".gitmodules", ".gitkeep"})) return FileKind::Git;

    const size_t dot = name.rfind('.');
    if (dot == std::string::npos || dot == 0 || dot + 1 >= name.size()) return FileKind::Other;
    const std::string_view ext(name.data() + dot, name.size() - dot);

    if (inList(ext, {".cpp", ".cc", ".cxx", ".ixx", ".cppm", ".inl", ".ipp"})) return FileKind::Cpp;
    if (inList(ext, {".h", ".hh", ".hpp", ".hxx"})) return FileKind::CppHeader;
    if (ext == ".c") return FileKind::C;
    if (ext == ".cmake") return FileKind::Cmake;
    if (inList(ext, {".md", ".markdown", ".mdx"})) return FileKind::Markdown;
    if (inList(ext, {".json", ".jsonc", ".jsonl"})) return FileKind::Json;
    if (inList(ext, {".py", ".pyw", ".pyi"})) return FileKind::Python;
    if (inList(ext, {".js", ".mjs", ".cjs", ".jsx"})) return FileKind::Js;
    if (inList(ext, {".ts", ".mts", ".cts", ".tsx"})) return FileKind::Ts;
    if (inList(ext, {".html", ".htm", ".xhtml"})) return FileKind::Html;
    if (inList(ext, {".css", ".scss", ".sass", ".less"})) return FileKind::Css;
    if (inList(ext, {".sh", ".bash", ".zsh", ".ps1", ".psm1", ".bat", ".cmd"})) return FileKind::Shell;
    if (inList(ext, {".png", ".jpg", ".jpeg", ".gif", ".bmp", ".ico", ".webp", ".svg", ".tif", ".tiff"})) return FileKind::Image;
    if (inList(ext, {".wav", ".mp3", ".ogg", ".flac", ".m4a", ".aac", ".wma", ".opus"})) return FileKind::Audio;
    if (inList(ext, {".txt", ".log", ".ini", ".cfg", ".conf", ".toml", ".yaml", ".yml", ".xml", ".csv"})) return FileKind::Text;
    return FileKind::Other;
}

FileKind fileKindOf(const std::filesystem::path& path) { return fileKindOf(std::string_view(core::toUtf8(path.filename().wstring()))); }

FileKindInfo fileKindInfo(FileKind kind) {
    const size_t idx = indexOf(kind);
    FileKindInfo info = kInfo[idx];
    switch (static_cast<FileKind>(idx)) {
        case FileKind::CppHeader: info.label = core::tr("C++ ヘッダー"); break;
        case FileKind::Shell: info.label = core::tr("シェル"); break;
        case FileKind::Image: info.label = core::tr("画像"); break;
        case FileKind::Audio: info.label = core::tr("音声"); break;
        case FileKind::Text: info.label = core::tr("テキスト"); break;
        case FileKind::Other: info.label = core::tr("その他"); break;
        default: break;
    }
    return info;
}

std::optional<FileKind> fileKindFromId(std::string_view id) {
    if (id.empty()) return std::nullopt;
    for (size_t i = 1; i < kKindCount; ++i)
        if (kInfo[i].id == id) return static_cast<FileKind>(i);
    return std::nullopt;
}

Color fileKindColor(FileKind kind) {
    const size_t i = indexOf(kind);
    return gCustomColors[i].value_or(kInfo[i].defaultColor);
}

bool hasCustomFileKindColor(FileKind kind) { return gCustomColors[indexOf(kind)].has_value(); }

void setCustomFileKindColor(FileKind kind, Color color) {
    if (kind == FileKind::None || kind >= FileKind::Count) return;
    gCustomColors[indexOf(kind)] = Color{color.rgb & 0xFFFFFFu, 1.0f};
}

void resetCustomFileKindColor(FileKind kind) {
    if (kind == FileKind::None || kind >= FileKind::Count) return;
    gCustomColors[indexOf(kind)].reset();
}

void clearCustomFileKindColors() {
    for (auto& c : gCustomColors) c.reset();
}

std::optional<Color> parseHexColor(std::string_view hex) {
    if (hex.size() != 7 || hex[0] != '#') return std::nullopt;
    uint32_t rgb = 0;
    for (size_t i = 1; i < 7; ++i) {
        const int d = hexDigit(hex[i]);
        if (d < 0) return std::nullopt;
        rgb = (rgb << 4) | static_cast<uint32_t>(d);
    }
    return Color{rgb, 1.0f};
}

std::string formatHexColor(Color c) {
    char buf[8]{};
    std::snprintf(buf, sizeof buf, "#%06x", static_cast<unsigned>(c.rgb & 0xFFFFFFu));
    return buf;
}

}  // namespace ui
