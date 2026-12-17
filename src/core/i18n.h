// 表示言語の切り替えと文字列の翻訳 (日本語の原文をキーにする)
#pragma once
#include <format>
#include <optional>
#include <string>
#include <string_view>

namespace core {

enum class Lang { Ja, En };

void setLanguage(Lang lang);
Lang language();

// "ja" / "en" (大文字小文字を区別しない)。該当しなければ nullopt
std::optional<Lang> parseLanguage(std::string_view text);
const char* languageCode(Lang lang);

// 優先順: 環境変数 CPP_EDITOR_LANG → state.json の "language" → Windows の表示言語
Lang detectLanguage(std::string_view stateLang = {});
// core::dataDir() / "state.json" を読んで detectLanguage に渡す (probe 用)
Lang detectLanguageFromDataDir();

// 日本語の原文をそのままキーにして返す。日本語のときは表を作らず引数をそのまま返す
const char* tr(const char* ja);

// {} プレースホルダー付きの翻訳。std::vformat を使う
template <class... Args>
std::string trf(const char* ja, const Args&... args) {
    return std::vformat(tr(ja), std::make_format_args(args...));
}

}  // namespace core
