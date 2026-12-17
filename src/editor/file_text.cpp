#include "editor/file_text.h"

#include <windows.h>

#include <algorithm>
#include <array>

namespace editor {

namespace {

constexpr std::string_view kBomUtf8 = "\xEF\xBB\xBF";
constexpr std::string_view kBomLe = "\xFF\xFE";
constexpr std::string_view kBomBe = "\xFE\xFF";

std::optional<std::wstring> widen(std::string_view s, UINT codePage) {
    if (s.empty()) return std::wstring();
    const int n = MultiByteToWideChar(codePage, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return std::nullopt;
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(codePage, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::optional<std::string> narrow(std::wstring_view w) {
    if (w.empty()) return std::string();
    const int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::nullopt;
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring fromUtf16(std::string_view bytes, bool bigEndian) {
    std::wstring w(bytes.size() / 2, L'\0');
    for (size_t i = 0; i < w.size(); ++i) {
        const auto a = static_cast<unsigned char>(bytes[i * 2]), b = static_cast<unsigned char>(bytes[i * 2 + 1]);
        w[i] = static_cast<wchar_t>(bigEndian ? (a << 8 | b) : (b << 8 | a));
    }
    return w;
}

Eol majorityEol(std::string_view s) {
    size_t lf = 0, crlf = 0;
    for (size_t i = s.find('\n'); i != std::string_view::npos; i = s.find('\n', i + 1)) {
        if (i > 0 && s[i - 1] == '\r') ++crlf;
        else ++lf;
    }
    return lf > crlf ? Eol::Lf : Eol::CrLf;
}

std::wstring lowerExtension(const std::filesystem::path& p) {
    std::wstring e = p.extension().wstring();
    for (auto& c : e) c = static_cast<wchar_t>(towlower(c));
    return e;
}

template <size_t N>
bool oneOf(std::wstring_view s, const std::array<std::wstring_view, N>& list) {
    return std::find(list.begin(), list.end(), s) != list.end();
}

std::vector<LanguageSpec>& pluginLanguageTable() {
    static std::vector<LanguageSpec> table;
    return table;
}

const std::vector<LanguageSpec>& builtinLanguageTable() {
    static const std::vector<LanguageSpec> table = {
        {"c", {L".c"}, Language::Cpp, {}, {}},
        {"cpp", {L".cc", L".cpp", L".cxx", L".h", L".hh", L".hpp", L".hxx", L".ixx", L".inl", L".ipp"}, Language::Cpp, {}, {}},
        {"cmake", {L".cmake"}, Language::Cmake, {}, {}},
        {"json", {L".json", L".jsonc"}, Language::Json, {}, {}},
        {"markdown", {L".md", L".markdown"}, Language::Markdown, {}, {}},
        {"python", {L".py", L".pyw"}, Language::Python, {}, {}},
        {"asm", {L".asm", L".s", L".cod"}, Language::Asm, {}, {}},
        {"javascript", {L".js", L".mjs", L".cjs"}, Language::Js, {}, {}},
        {"javascriptreact", {L".jsx"}, Language::Js, {}, {}},
        {"typescript", {L".ts", L".mts", L".cts"}, Language::Js, {}, {}},
        {"typescriptreact", {L".tsx"}, Language::Js, {}, {}},
        {"html", {L".html", L".htm"}, Language::Html, {}, {}},
        {"css", {L".css"}, Language::Css, {}, {}},
        {"scss", {L".scss"}, Language::Css, {}, {{"lexer.css.scss.language", "1"}}},
        {"less", {L".less"}, Language::Css, {}, {{"lexer.css.less.language", "1"}}},
        {"ini", {L".ini", L".properties", L".cfg"}, Language::Props, {}, {}},
        {"hlsl", {L".hlsl"}, Language::Cpp, {}, {}},
        {"glsl", {L".glsl"}, Language::Cpp, {}, {}},
        {"rc", {L".rc"}, Language::Cpp, {}, {}},
        {"csharp", {L".cs"}, Language::Cpp, {}, {}},
        {"java", {L".java"}, Language::Cpp, {}, {}},
    };
    return table;
}

const LanguageSpec* findByExtension(const std::vector<LanguageSpec>& table, std::wstring_view ext) {
    if (ext.empty()) return nullptr;
    for (const auto& spec : table) {
        if (std::ranges::find(spec.extensions, ext) != spec.extensions.end()) return &spec;
    }
    return nullptr;
}

}  // namespace

std::optional<FileText> decodeFile(std::string_view bytes) {
    FileText r;
    const auto finish = [&](std::optional<std::string> text, Encoding e) -> std::optional<FileText> {
        if (!text) return std::nullopt;
        r.text = std::move(*text);
        r.encoding = e;
        r.eol = majorityEol(r.text);
        return std::move(r);
    };
    if (bytes.starts_with(kBomLe) || bytes.starts_with(kBomBe)) {
        if (bytes.size() % 2) return std::nullopt;
        const bool big = bytes.starts_with(kBomBe);
        return finish(narrow(fromUtf16(bytes.substr(2), big)), big ? Encoding::Utf16Be : Encoding::Utf16Le);
    }
    if (bytes.substr(0, 8192).find('\0') != std::string_view::npos) return std::nullopt;
    const bool bom = bytes.starts_with(kBomUtf8);
    const std::string_view body = bom ? bytes.substr(3) : bytes;
    if (widen(body, CP_UTF8)) return finish(std::string(body), bom ? Encoding::Utf8Bom : Encoding::Utf8);
    if (bom) return std::nullopt;
    const auto w = widen(bytes, 932);
    // CP932 にない 1 バイト (0x80 0xA0 0xFD-0xFF) は、エラーにならず制御文字か私用領域に写される
    if (!w || std::ranges::any_of(*w, [](wchar_t c) { return c == 0x80 || c == 0xA0 || (c >= 0xF8F0 && c <= 0xF8F3); }))
        return std::nullopt;
    return finish(narrow(*w), Encoding::Cp932);
}

std::optional<std::string> encodeFile(std::string_view utf8, Encoding encoding) {
    if (encoding == Encoding::Utf8) return std::string(utf8);
    if (encoding == Encoding::Utf8Bom) return std::string(kBomUtf8) + std::string(utf8);
    const auto w = widen(utf8, CP_UTF8);
    if (!w) return std::nullopt;
    if (encoding == Encoding::Cp932) {
        if (w->empty()) return std::string();
        BOOL lost = FALSE;
        const int size = static_cast<int>(w->size());
        const int n = WideCharToMultiByte(932, WC_NO_BEST_FIT_CHARS, w->data(), size, nullptr, 0, nullptr, &lost);
        if (n <= 0 || lost) return std::nullopt;
        std::string s(static_cast<size_t>(n), '\0');
        WideCharToMultiByte(932, WC_NO_BEST_FIT_CHARS, w->data(), size, s.data(), n, nullptr, nullptr);
        return s;
    }
    const bool big = encoding == Encoding::Utf16Be;
    std::string s(big ? kBomBe : kBomLe);
    s.reserve(2 + w->size() * 2);
    for (const wchar_t c : *w) {
        const char lo = static_cast<char>(c & 0xFF), hi = static_cast<char>(c >> 8);
        s += big ? hi : lo;
        s += big ? lo : hi;
    }
    return s;
}

const char* encodingName(Encoding e) {
    switch (e) {
        case Encoding::Utf8: return "UTF-8";
        case Encoding::Utf8Bom: return "UTF-8 (BOM)";
        case Encoding::Utf16Le: return "UTF-16 LE";
        case Encoding::Utf16Be: return "UTF-16 BE";
        case Encoding::Cp932: return "Shift_JIS";
    }
    return "";
}

std::string applyEdits(std::string_view text, const std::vector<lsp::TextEdit>& edits) {
    if (edits.empty()) return std::string(text);
    std::vector<size_t> lines{0};
    for (size_t i = text.find('\n'); i != std::string_view::npos; i = text.find('\n', i + 1)) lines.push_back(i + 1);
    const auto offset = [&](const lsp::Pos& p) {
        if (p.line < 0) return size_t{0};
        const auto line = static_cast<size_t>(p.line);
        if (line >= lines.size()) return text.size();
        size_t end = line + 1 < lines.size() ? lines[line + 1] - 1 : text.size();
        if (end > lines[line] && line + 1 < lines.size() && text[end - 1] == '\r') --end;
        return std::min(lines[line] + static_cast<size_t>(std::max(p.col, 0)), end);
    };
    struct Item {
        size_t start, end;
        const std::string* text;
    };
    std::vector<Item> items;
    items.reserve(edits.size());
    for (const auto& e : edits) {
        const size_t s = offset(e.range.start);
        items.push_back({s, std::max(s, offset(e.range.end)), &e.text});
    }
    std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.start < b.start; });
    std::string out;
    size_t at = 0;
    for (const auto& i : items) {
        if (i.start > at) out += text.substr(at, i.start - at);
        out += *i.text;
        at = std::max(at, i.end);
    }
    out += text.substr(at);
    return out;
}

bool setPluginLanguages(std::vector<LanguageSpec> specs) {
    if (pluginLanguageTable() == specs) return false;
    pluginLanguageTable() = std::move(specs);
    return true;
}

const LanguageSpec& languageSpecOf(const std::filesystem::path& p) {
    static const LanguageSpec kPlain{"plaintext", {}, Language::Plain, {}, {}};
    const auto& builtins = builtinLanguageTable();
    const std::wstring ext = lowerExtension(p);

    if (isCppFile(p)) {
        if (const auto* spec = findByExtension(builtins, ext)) return *spec;
        return builtins[1];
    }
    if (const auto* spec = findByExtension(pluginLanguageTable(), ext)) return *spec;
    if (_wcsicmp(p.filename().c_str(), L"CMakeLists.txt") == 0) return builtins[2];
    if (const auto* spec = findByExtension(builtins, ext)) return *spec;
    return kPlain;
}

Language languageOf(const std::filesystem::path& p) { return languageSpecOf(p).kind; }

std::string languageIdOf(const std::filesystem::path& p) { return languageSpecOf(p).id; }

std::optional<Language> languageKindFromLexerName(std::string_view name) {
    if (name == "cpp") return Language::Cpp;
    if (name == "cmake") return Language::Cmake;
    if (name == "json") return Language::Json;
    if (name == "markdown") return Language::Markdown;
    if (name == "python") return Language::Python;
    if (name == "asm") return Language::Asm;
    if (name == "html" || name == "hypertext") return Language::Html;
    if (name == "css") return Language::Css;
    if (name == "props") return Language::Props;
    return std::nullopt;
}

bool isCppFile(const std::filesystem::path& p) {
    static constexpr std::array<std::wstring_view, 11> list{L".c", L".cc", L".cpp", L".cxx", L".h", L".hh",
                                                            L".hpp", L".hxx", L".ixx", L".inl", L".ipp"};
    return oneOf(lowerExtension(p), list);
}

}  // namespace editor
