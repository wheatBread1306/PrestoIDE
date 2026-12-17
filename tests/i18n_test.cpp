#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include <windows.h>

#include <filesystem>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/files.h"
#include "core/i18n.h"
#include "core/text.h"

namespace fs = std::filesystem;

namespace {

struct Entry {
    std::string_view ja;
    std::string_view en;
};

const std::vector<Entry>& allEntries() {
    static const std::vector<Entry> list = {
#include "core/i18n_en.inc"
    };
    return list;
}

// std::format のプレースホルダー数を数える ({{ と }} はエスケープとして飛ばす)
int countPlaceholders(std::string_view s) {
    int count = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '{') {
            if (i + 1 < s.size() && s[i + 1] == '{') {
                ++i;
                continue;
            }
            const size_t close = s.find('}', i + 1);
            if (close == std::string_view::npos) return -1;
            ++count;
            i = close;
        } else if (s[i] == '}') {
            if (i + 1 < s.size() && s[i + 1] == '}') {
                ++i;
                continue;
            }
            return -1;
        }
    }
    return count;
}

bool hasJapanese(std::string_view utf8) {
    for (size_t i = 0; i < utf8.size();) {
        const auto b0 = static_cast<unsigned char>(utf8[i]);
        uint32_t cp = 0;
        size_t len = 1;
        if (b0 < 0x80) {
            cp = b0;
        } else if ((b0 & 0xE0) == 0xC0 && i + 1 < utf8.size()) {
            cp = ((b0 & 0x1Fu) << 6) | (static_cast<unsigned char>(utf8[i + 1]) & 0x3Fu);
            len = 2;
        } else if ((b0 & 0xF0) == 0xE0 && i + 2 < utf8.size()) {
            cp = ((b0 & 0x0Fu) << 12) | ((static_cast<unsigned char>(utf8[i + 1]) & 0x3Fu) << 6) |
                 (static_cast<unsigned char>(utf8[i + 2]) & 0x3Fu);
            len = 3;
        } else if ((b0 & 0xF8) == 0xF0 && i + 3 < utf8.size()) {
            cp = ((b0 & 0x07u) << 18) | ((static_cast<unsigned char>(utf8[i + 1]) & 0x3Fu) << 12) |
                 ((static_cast<unsigned char>(utf8[i + 2]) & 0x3Fu) << 6) |
                 (static_cast<unsigned char>(utf8[i + 3]) & 0x3Fu);
            len = 4;
        }
        i += len;
        if ((cp >= 0x3000 && cp <= 0x303F) ||  // CJK 句読点
            (cp >= 0x3040 && cp <= 0x309F) ||  // ひらがな
            (cp >= 0x30A0 && cp <= 0x30FF) ||  // カタカナ
            (cp >= 0x4E00 && cp <= 0x9FFF) ||  // 漢字
            (cp >= 0xFF01 && cp <= 0xFF60)) {  // 全角記号
            return true;
        }
    }
    return false;
}

bool isIdentChar(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

struct Token {
    enum class Kind { Ident, String, LParen, RParen, Comma, Other };
    Kind kind = Kind::Other;
    std::string text;
    int line = 1;
};

// C++ ソースの簡易トークナイザ。コメントを飛ばし、隣接する文字列リテラルを 1 つに連結する
std::vector<Token> tokenize(std::string_view src) {
    std::vector<Token> out;
    size_t i = 0;
    int line = 1;
    const auto advance = [&] {
        if (src[i] == '\n') ++line;
        ++i;
    };

    auto parseQuoted = [&](std::string& value) {
        advance();  // opening "
        while (i < src.size()) {
            const char c = src[i];
            if (c == '"') {
                advance();
                return;
            }
            if (c == '\\' && i + 1 < src.size()) {
                advance();
                const char esc = src[i];
                advance();
                switch (esc) {
                    case 'n': value += '\n'; break;
                    case 'r': value += '\r'; break;
                    case 't': value += '\t'; break;
                    case '\\': value += '\\'; break;
                    case '"': value += '"'; break;
                    case '\'': value += '\''; break;
                    case '0': value += '\0'; break;
                    default:
                        value += '\\';
                        value += esc;
                        break;
                }
                continue;
            }
            value += c;
            advance();
        }
    };

    auto parseRaw = [&](std::string& value) {
        advance();  // opening "
        std::string delim;
        while (i < src.size() && src[i] != '(') {
            delim += src[i];
            advance();
        }
        if (i < src.size()) advance();  // '('
        const std::string end = ")" + delim + "\"";
        const size_t pos = src.find(end, i);
        if (pos == std::string_view::npos) {
            i = src.size();
            return;
        }
        for (size_t k = i; k < pos; ++k) {
            if (src[k] == '\n') ++line;
        }
        value.append(src.substr(i, pos - i));
        i = pos + end.size();
    };

    while (i < src.size()) {
        const char c = src[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            advance();
            continue;
        }
        // コメント
        if (c == '/' && i + 1 < src.size() && src[i + 1] == '/') {
            while (i < src.size() && src[i] != '\n') advance();
            continue;
        }
        if (c == '/' && i + 1 < src.size() && src[i + 1] == '*') {
            advance();
            advance();
            while (i + 1 < src.size() && !(src[i] == '*' && src[i + 1] == '/')) advance();
            if (i + 1 < src.size()) {
                advance();
                advance();
            }
            continue;
        }
        // 文字リテラル
        if (c == '\'') {
            advance();
            while (i < src.size() && src[i] != '\'') {
                if (src[i] == '\\' && i + 1 < src.size()) advance();
                advance();
            }
            if (i < src.size()) advance();
            out.push_back({Token::Kind::Other, "'", line});
            continue;
        }
        // Raw string (R"...", LR"...", u8R"...")
        size_t prefixLen = 0;
        if (c == 'R' && i + 1 < src.size() && src[i + 1] == '"') prefixLen = 1;
        else if ((c == 'L' || c == 'u' || c == 'U') && i + 2 < src.size() && src[i + 1] == 'R' && src[i + 2] == '"') prefixLen = 2;
        else if (c == 'u' && i + 3 < src.size() && src[i + 1] == '8' && src[i + 2] == 'R' && src[i + 3] == '"') prefixLen = 3;
        if (prefixLen > 0) {
            const int startLine = line;
            for (size_t k = 0; k < prefixLen; ++k) advance();
            std::string val;
            parseRaw(val);
            if (!out.empty() && out.back().kind == Token::Kind::String) out.back().text += val;
            else out.push_back({Token::Kind::String, std::move(val), startLine});
            continue;
        }
        // 通常文字列リテラル ("...", L"...", u8"...")
        size_t strPrefix = 0;
        if (c == '"') strPrefix = 0;
        else if ((c == 'L' || c == 'u' || c == 'U') && i + 1 < src.size() && src[i + 1] == '"') strPrefix = 1;
        else if (c == 'u' && i + 2 < src.size() && src[i + 1] == '8' && src[i + 2] == '"') strPrefix = 2;
        else strPrefix = std::string::npos;
        if (strPrefix != std::string::npos) {
            const int startLine = line;
            for (size_t k = 0; k < strPrefix; ++k) advance();
            std::string val;
            parseQuoted(val);
            if (!out.empty() && out.back().kind == Token::Kind::String) out.back().text += val;
            else out.push_back({Token::Kind::String, std::move(val), startLine});
            continue;
        }
        // 識別子
        if (isIdentChar(c)) {
            const int startLine = line;
            const size_t start = i;
            while (i < src.size() && isIdentChar(src[i])) advance();
            out.push_back({Token::Kind::Ident, std::string(src.substr(start, i - start)), startLine});
            continue;
        }
        if (c == '(') out.push_back({Token::Kind::LParen, "(", line});
        else if (c == ')') out.push_back({Token::Kind::RParen, ")", line});
        else if (c == ',') out.push_back({Token::Kind::Comma, ",", line});
        else out.push_back({Token::Kind::Other, std::string(1, c), line});
        advance();
    }
    return out;
}

fs::path srcRoot() { return fs::path(TEST_DATA_DIR).parent_path().parent_path() / L"src"; }

std::string normalizeRel(const fs::path& p, const fs::path& root) {
    std::string s = core::pathUtf8(p.lexically_relative(root));
    for (char& c : s)
        if (c == '\\') c = '/';
    return s;
}

// 画面表示以外の日本語文字列 (コンパイラ出力の解析用・区切り文字など) の明示的な許可リスト
bool isAllowlisted(const std::string& relPath, const std::string& text) {
    if (relPath == "project/diagnostics.cpp") {
        return text == "エラー " || text == "警告 " || text == "致命的な" || text == "メモ: ";
    }
    if (relPath == "project/project.cpp") {
        return text == "メモ: インクルード ファイル:";
    }
    if (relPath == "terminal/file_link.cpp") {
        // 全角の括弧・句読点 (パス区切り用)
        return true;
    }
    if (relPath == "app/test_server.cpp") {
        // テスト用 RPC サーバー (画面表示ではない)
        return true;
    }
    if (relPath == "app/main_commands.cpp") {
        // 言語選択のネイティブ表記は翻訳しない
        return text == "日本語";
    }
    if (relPath == "app/warmup.cpp") {
        // DirectWrite のフォント・字形キャッシュを温める非表示のダミー描画
        return text == "Ab 検出…";
    }
    if (relPath == "app/feature_build.cpp") {
        // テスト用 RPC のエラー応答
        return text == "その文字を含む、場所つきの行がない";
    }
    if (relPath == "app/feature_debug.cpp") {
        // テスト用 RPC のエラー応答
        return text == "その名前の見出しも変数もない: ";
    }
    if (relPath == "app/feature_git.cpp") {
        // テスト用 RPC のエラー応答
        return text == "履歴にない" || text == "未プッシュ一覧にない" || text == "一覧にない";
    }
    if (relPath == "app/main_window.cpp") {
        // テスト用 RPC のエラー応答
        return text == "知らない種類: " || text == "色の形式が違う: ";
    }
    if (relPath == "app/feature_asm.cpp") {
        // テスト用 RPC のエラー応答
        return text == "アセンブリが開いていない";
    }
    if (relPath == "app/feature_browser.cpp") {
        // テスト用 RPC のエラー応答
        return text == "ブラウザーが開いていない" || text == "知らない browser action: ";
    }
    if (relPath == "app/feature_markdown.cpp") {
        // テスト用 RPC のエラー応答
        return text == "Markdown プレビューが開いていない" || text == "知らない markdown action: ";
    }
    return false;
}

}  // namespace

TEST_CASE("i18n runtime behavior") {
    CHECK(core::parseLanguage("ja") == core::Lang::Ja);
    CHECK(core::parseLanguage("JA") == core::Lang::Ja);
    CHECK(core::parseLanguage("en") == core::Lang::En);
    CHECK(core::parseLanguage(" En ") == core::Lang::En);
    CHECK_FALSE(core::parseLanguage("fr").has_value());
    CHECK_FALSE(core::parseLanguage("").has_value());
    CHECK(std::string_view(core::languageCode(core::Lang::Ja)) == "ja");
    CHECK(std::string_view(core::languageCode(core::Lang::En)) == "en");

    core::setLanguage(core::Lang::Ja);
    CHECK(core::language() == core::Lang::Ja);
    CHECK(std::string_view(core::tr("確認")) == "確認");
    CHECK(core::trf("エラー {}、警告 {}", 2, 3) == "エラー 2、警告 3");

    core::setLanguage(core::Lang::En);
    CHECK(core::language() == core::Lang::En);
    CHECK(std::string_view(core::tr("確認")) == "Confirm");
    CHECK(core::trf("エラー {}、警告 {}", 2, 3) == "2 error(s), 3 warning(s)");
    // 表に無い文字列は原文をそのまま返す
    CHECK(std::string_view(core::tr("__untranslated_key__")) == "__untranslated_key__");

    // 優先順: 環境変数 CPP_EDITOR_LANG > stateLang > OS
    wchar_t prev[64]{};
    const DWORD prevLen = GetEnvironmentVariableW(L"CPP_EDITOR_LANG", prev, 64);
    SetEnvironmentVariableW(L"CPP_EDITOR_LANG", L"en");
    CHECK(core::detectLanguage("ja") == core::Lang::En);
    SetEnvironmentVariableW(L"CPP_EDITOR_LANG", L"ja");
    CHECK(core::detectLanguage("en") == core::Lang::Ja);
    SetEnvironmentVariableW(L"CPP_EDITOR_LANG", nullptr);
    CHECK(core::detectLanguage("en") == core::Lang::En);
    CHECK(core::detectLanguage("ja") == core::Lang::Ja);
    if (prevLen > 0 && prevLen < 64) SetEnvironmentVariableW(L"CPP_EDITOR_LANG", prev);
    else SetEnvironmentVariableW(L"CPP_EDITOR_LANG", nullptr);

    core::setLanguage(core::Lang::Ja);
}

TEST_CASE("i18n translation table integrity") {
    const auto& entries = allEntries();
    CHECK(!entries.empty());

    std::unordered_map<std::string_view, std::string_view> seen;
    for (const auto& e : entries) {
        INFO("ja = " << e.ja << ", en = " << e.en);
        CHECK(!e.ja.empty());
        CHECK(!e.en.empty());
        CHECK(seen.emplace(e.ja, e.en).second);  // 重複キーがないこと

        const int jaCount = countPlaceholders(e.ja);
        const int enCount = countPlaceholders(e.en);
        CHECK(jaCount >= 0);
        CHECK(enCount >= 0);
        CHECK(jaCount == enCount);
    }
}

TEST_CASE("i18n source audit") {
    std::unordered_map<std::string_view, std::string_view> table;
    for (const auto& e : allEntries()) table.emplace(e.ja, e.en);

    const fs::path root = srcRoot();
    REQUIRE(fs::is_directory(root));

    std::vector<std::string> missingFromTable;
    std::vector<std::string> unwrappedJapanese;

    for (const auto& entry : fs::recursive_directory_iterator(root)) {
        if (!entry.is_regular_file()) continue;
        const std::wstring ext = entry.path().extension().wstring();
        if (ext != L".h" && ext != L".cpp") continue;

        const std::string rel = normalizeRel(entry.path(), root);

        const auto bytes = core::readFile(entry.path());
        REQUIRE(bytes.has_value());
        const auto tokens = tokenize(*bytes);

        for (size_t i = 0; i < tokens.size(); ++i) {
            if (tokens[i].kind != Token::Kind::String) continue;

            // 直前が tr( または trf( か?
            const bool wrapped = i >= 2 && tokens[i - 1].kind == Token::Kind::LParen &&
                                 tokens[i - 2].kind == Token::Kind::Ident &&
                                 (tokens[i - 2].text == "tr" || tokens[i - 2].text == "trf");
            if (wrapped) {
                if (!table.contains(tokens[i].text)) {
                    missingFromTable.push_back(rel + ":" + std::to_string(tokens[i].line) + ": " + tokens[i].text);
                }
                continue;
            }

            if (!hasJapanese(tokens[i].text)) continue;

            // デバッグ出力 (OutputDebugStringA / OutputDebugStringW) はログ専用として対象外
            const bool isDebugLog = i >= 2 && tokens[i - 1].kind == Token::Kind::LParen &&
                                    tokens[i - 2].kind == Token::Kind::Ident &&
                                    (tokens[i - 2].text == "OutputDebugStringA" ||
                                     tokens[i - 2].text == "OutputDebugStringW");
            if (isDebugLog) continue;

            if (isAllowlisted(rel, tokens[i].text)) continue;

            unwrappedJapanese.push_back(rel + ":" + std::to_string(tokens[i].line) + ": " + tokens[i].text);
        }
    }

    if (!missingFromTable.empty()) {
        std::string msg = "i18n_en.inc に無い tr/trf キー:\n";
        for (const auto& s : missingFromTable) msg += "  " + s + "\n";
        FAIL_CHECK(msg);
    }
    if (!unwrappedJapanese.empty()) {
        std::string msg = "tr/trf で包まれていない日本語リテラル:\n";
        for (const auto& s : unwrappedJapanese) msg += "  " + s + "\n";
        FAIL_CHECK(msg);
    }
}
