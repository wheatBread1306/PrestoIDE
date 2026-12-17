// ファイルの文字コードと改行。編集中は必ず UTF-8 で、保存するときに元の形へ戻す
#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "lsp/client.h"

namespace editor {

enum class Encoding { Utf8, Utf8Bom, Utf16Le, Utf16Be, Cp932 };
enum class Eol { Lf, CrLf };

struct FileText {
    std::string text;  // UTF-8、BOM なし。改行はファイルのまま (混在も保つ)
    Encoding encoding = Encoding::Utf8;
    Eol eol = Eol::CrLf;  // 多い方 (同数なら CrLf)。新しく打つ改行に使う。改行がなければ CrLf
};

// BOM → 正しい UTF-8 → CP932 の順に判定する。
// 先頭 8KB に NUL があれば (UTF-16 の BOM つきを除く) バイナリ。バイナリか、どれでも正しく読めなければ nullopt
std::optional<FileText> decodeFile(std::string_view bytes);
// 元の文字コードで表せない文字があれば nullopt (呼び出し側が UTF-8 で保存するかを聞く)
std::optional<std::string> encodeFile(std::string_view utf8, Encoding encoding);
const char* encodingName(Encoding e);  // "UTF-8" "UTF-8 (BOM)" "UTF-16 LE" "UTF-16 BE" "Shift_JIS"

// 重ならない編集をまとめて適用する。位置は適用前のもの。行や列が範囲外なら末尾に丸める (列は改行の手前まで)。順序は問わない。
// 同じ位置への挿入は、渡された順に並ぶ
std::string applyEdits(std::string_view text, const std::vector<lsp::TextEdit>& edits);

enum class Language { Plain, Cpp, Cmake, Json, Markdown, Python, Asm, Js, Html, Css, Props };

struct LanguageSpec {
    std::string id;                          // LSP の languageId にも使う。例 "typescript"
    std::vector<std::wstring> extensions;    // 小文字、"." 付き。例 L".ts"
    Language kind = Language::Plain;         // lexer と色の系統
    std::vector<std::string> keywords;       // 空なら kind の既定。i 番目を SCI_SETKEYWORDS(i) に渡す
    std::vector<std::pair<std::string, std::string>> properties;  // SCI_SETPROPERTY に追加で渡す
    bool operator==(const LanguageSpec&) const = default;
};

// 本体の表の上に、プラグインの宣言を重ねる。UI スレッドから呼ぶ。C/C++ の拡張子（isCppFile）は上書きしない
// 前と同じなら false (開いている文書の色分けを作り直さなくてよい)
bool setPluginLanguages(std::vector<LanguageSpec> specs);
// path に合う宣言。プラグイン → 本体の順に探す。CMakeLists.txt は cmake。合わなければ id "plaintext"、kind Plain のもの
const LanguageSpec& languageSpecOf(const std::filesystem::path& p);
Language languageOf(const std::filesystem::path& p);     // languageSpecOf(p).kind を返す
std::string languageIdOf(const std::filesystem::path& p); // languageSpecOf(p).id
// plugin.json の "lexer" の名前から kind へ。知らない名前は nullopt
std::optional<Language> languageKindFromLexerName(std::string_view name);  // cpp cmake json markdown python asm html css props
bool isCppFile(const std::filesystem::path& p);  // clangd に渡すもの: .c .cc .cpp .cxx .h .hh .hpp .hxx .ixx .inl .ipp

}  // namespace editor
