// cl /FAsu のリストを、画面に出す行だけにする
#include <windows.h>

#include <dbghelp.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#include "asm/asm_view.h"
#include "core/text.h"

namespace asmview {
namespace {

using sv = std::string_view;

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\r'; }
bool isDigit(char c) { return c >= '0' && c <= '9'; }
// シンボルに使われる文字。<lambda_1> のような名前と、UTF-8 の日本語を含む
bool isSymbolChar(char c) {
    return isDigit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$' || c == '?' || c == '@' ||
           c == '<' || c == '>' || static_cast<unsigned char>(c) >= 0x80;
}

sv trim(sv s) {
    while (!s.empty() && isSpace(s.front())) s.remove_prefix(1);
    while (!s.empty() && isSpace(s.back())) s.remove_suffix(1);
    return s;
}

sv firstWord(sv s) {
    size_t n = 0;
    while (n < s.size() && !isSpace(s[n])) ++n;
    return s.substr(0, n);
}

// 1 行を取り出して進める
sv nextLine(sv& rest) {
    const size_t eol = rest.find('\n');
    const sv line = rest.substr(0, eol);
    rest.remove_prefix(eol == sv::npos ? rest.size() : eol + 1);
    return line;
}

// 「; 24   : ソース」の行番号。違えば 0
int sourceLineOf(sv line) {
    if (!line.starts_with("; ")) return 0;
    line.remove_prefix(2);
    int n = 0;
    const auto [end, ec] = std::from_chars(line.data(), line.data() + line.size(), n);
    if (ec != std::errc()) return 0;
    line = trim(line.substr(static_cast<size_t>(end - line.data())));
    return line.starts_with(':') ? n : 0;
}

// ---- 名前を読める形にする ----

std::string undecorate(sv name) {
    // dbghelp はスレッドセーフではない
    static std::mutex mutex;
    constexpr DWORD kNoClassOrStruct = 0x8000;  // DbgHelp.h には無いが、型の前の class / struct を省く
    constexpr DWORD kFlags = UNDNAME_NO_MS_KEYWORDS | UNDNAME_NO_ACCESS_SPECIFIERS | UNDNAME_NO_FUNCTION_RETURNS |
                             UNDNAME_NO_ALLOCATION_MODEL | UNDNAME_NO_MEMBER_TYPE | UNDNAME_NO_THISTYPE | kNoClassOrStruct;
    const std::wstring wide = core::toWide(name);
    std::wstring buffer(8192, L'\0');
    DWORD n = 0;
    {
        std::lock_guard lock(mutex);
        n = UnDecorateSymbolNameW(wide.c_str(), buffer.data(), static_cast<DWORD>(buffer.size()), kFlags);
    }
    if (n == 0 || buffer[0] == L'?') return {};
    buffer.resize(wcsnlen(buffer.c_str(), buffer.size()));  // 日本語を含むと、戻り値 n は実際の長さより大きい
    std::string text = core::toUtf8(buffer);
    for (sv longName : {sv("std::basic_string<char,std::char_traits<char>,std::allocator<char> >"),
                        sv("std::basic_string<char,std::char_traits<char>,std::allocator<char>>")}) {
        for (size_t p = 0; (p = text.find(longName, p)) != std::string::npos;) text.replace(p, longName.size(), "std::string");
    }
    return text;
}

// 行末のコメントにある名前。「00000028H」のような数値なら空
sv commentName(sv comment) {
    comment = trim(comment);
    if (comment.ends_with(", COMDAT")) comment.remove_suffix(8);
    if (comment.ends_with('H') && std::all_of(comment.begin(), comment.end() - 1, [](char c) {
            return isDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        }))
        return {};
    return trim(comment);
}

// ---- 文字列定数 (??_C@_...) ----

// 「'one', 0aH, 00H」をバイト列に足す。読めない形なら false
bool appendBytes(sv s, std::string& out) {
    while (true) {
        s = trim(s);
        if (s.empty() || s.front() == ';') return true;
        if (s.front() == '\'') {
            s.remove_prefix(1);
            while (true) {
                const size_t q = s.find('\'');
                if (q == sv::npos) return false;
                out += s.substr(0, q);
                s.remove_prefix(q + 1);
                if (!s.starts_with('\'')) break;  // '' は ' そのもの
                out += '\'';
                s.remove_prefix(1);
            }
        } else {
            unsigned value = 0;
            const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), value, 16);
            if (ec != std::errc() || value > 0xFF) return false;
            s.remove_prefix(static_cast<size_t>(end - s.data()));
            if (!s.starts_with('H')) return false;
            s.remove_prefix(1);
            out += static_cast<char>(value);
        }
        s = trim(s);
        if (s.starts_with(',')) s.remove_prefix(1);
    }
}

std::string quoteLiteral(sv name, const std::string& bytes) {
    std::wstring wide;
    if (name.starts_with("??_C@_1")) {  // wchar_t の文字列
        for (size_t i = 0; i + 1 < bytes.size(); i += 2)
            wide += static_cast<wchar_t>(static_cast<unsigned char>(bytes[i]) | static_cast<unsigned char>(bytes[i + 1]) << 8);
    } else {
        wide = core::toWide(core::ensureUtf8(bytes));
    }
    while (!wide.empty() && wide.back() == L'\0') wide.pop_back();

    constexpr size_t kMax = 80;
    std::wstring text = L"\"";
    for (size_t i = 0; i < wide.size(); ++i) {
        const wchar_t c = wide[i];
        if (i >= kMax && !IS_LOW_SURROGATE(c)) {
            text += L"...";
            break;
        }
        if (c == L'\n') text += L"\\n";
        else if (c == L'\r') text += L"\\r";
        else if (c == L'\t') text += L"\\t";
        else if (c == L'\0') text += L"\\0";
        else if (c == L'"' || c == L'\\') (text += L'\\') += c;
        else if (c < 0x20) text += L'.';
        else text += c;
    }
    return core::toUtf8(text + L"\"");
}

std::unordered_map<sv, std::string> collectLiterals(sv listing) {
    std::unordered_map<sv, std::string> literals;
    sv name;
    std::string bytes;
    bool readable = false;
    const auto finish = [&] {
        if (!name.empty() && readable) literals.emplace(name, quoteLiteral(name, bytes));
        name = {};
        bytes.clear();
    };
    while (!listing.empty()) {
        sv line = nextLine(listing);
        if (line.starts_with("??_C@_")) {
            finish();
            const sv head = firstWord(line);
            line = trim(line.substr(head.size()));
            if (firstWord(line) == "DB") {
                name = head;
                readable = appendBytes(line.substr(2), bytes);
            }
        } else if (!name.empty()) {
            line = trim(line);
            if (firstWord(line) == "DB") readable = readable && appendBytes(line.substr(2), bytes);  // 長い文字列の続き
            else finish();
        }
    }
    finish();
    return literals;
}

// ---- 本体 ----

struct Item {
    bool label = false;
    sv text;  // 命令は行全体 (コメントつき)、ラベルは名前だけ
    int sourceLine = 0;
};

class Parser {
public:
    Parser(sv listing, const std::filesystem::path& source)
        : rest_(listing), sourceKey_(core::pathKey(source)), literals_(collectLiterals(listing)) {}

    std::vector<Line> run() {
        while (!rest_.empty()) {
            const sv line = nextLine(rest_);
            if (line.starts_with(';')) {
                comment(line);
            } else if (line.starts_with('\t') || line.starts_with(' ')) {
                if (inFunction_) statement(line);
            } else {
                definition(line);
            }
        }
        return std::move(out_);
    }

private:
    void comment(sv line) {
        if (line.starts_with("; File ")) {
            const sv path = trim(line.substr(7));
            auto [it, added] = isSource_.try_emplace(path, false);
            if (added) it->second = core::pathKey(core::pathFromUtf8(path)) == sourceKey_;
            inSource_ = it->second;
            sourceLine_ = 0;
        } else if (const int n = sourceLineOf(line)) {
            sourceLine_ = inSource_ ? n : 0;
        }
    }

    // 行頭から始まるもの。関数の始まりと終わり、ラベル以外は捨てる
    void definition(sv line) {
        const size_t semicolon = line.find(';');
        const sv code = trim(line.substr(0, semicolon));
        const sv name = firstWord(code);
        const sv kind = firstWord(trim(code.substr(name.size())));
        if (kind == "PROC") {
            inFunction_ = true;
            name_ = name;
            nameComment_ = semicolon == sv::npos ? sv{} : line.substr(semicolon + 1);
            sourceLine_ = 0;
            items_.clear();
            labels_.clear();
            used_.clear();
        } else if (kind == "ENDP") {
            if (inFunction_) finishFunction();
            inFunction_ = false;
        } else if (inFunction_ && kind.empty() && name.ends_with(':')) {
            labels_.push_back(name.substr(0, name.size() - 1));
        }
    }

    void statement(sv line) {
        const sv code = trim(line.substr(0, line.find(';')));
        const sv word = firstWord(code);
        if (word.empty() || word == "npad" || word == "ORG" || word == "ALIGN") return;
        rememberLabels(code);
        static constexpr std::array kData{sv("DB"), sv("DW"), sv("DD"), sv("DQ"), sv("DT")};
        if (std::find(kData.begin(), kData.end(), word) != kData.end()) {
            labels_.clear();  // 飛び表そのものの名前
            return;
        }
        for (sv label : labels_) items_.push_back({true, label, 0});
        labels_.clear();
        items_.push_back({false, line, sourceLine_});
    }

    void rememberLabels(sv code) {
        for (size_t i = code.find('$'); i != sv::npos; i = code.find('$', i)) {
            size_t end = i;
            while (end < code.size() && isSymbolChar(code[end])) ++end;
            if (i == 0 || !isSymbolChar(code[i - 1])) used_.insert(code.substr(i, end - i));
            i = end;
        }
    }

    void finishFunction() {
        if (std::none_of(items_.begin(), items_.end(), [](const Item& i) { return i.sourceLine > 0; })) return;
        out_.push_back({readable(name_, nameComment_) + ":", 0, true});
        for (const auto& item : items_) {
            if (!item.label) out_.push_back({instruction(item.text), item.sourceLine, false});
            else if (used_.contains(item.text)) out_.push_back({std::string(item.text) + ":", 0, false});
        }
    }

    std::string instruction(sv line) {
        const size_t semicolon = line.find(';');
        const sv comment = semicolon == sv::npos ? sv{} : line.substr(semicolon + 1);
        sv code = trim(line.substr(0, semicolon));
        const size_t tab = code.find('\t');
        std::string text = "    ";
        text += trim(code.substr(0, tab));
        if (tab == sv::npos) return text;
        code = trim(code.substr(tab));
        text.append(text.size() < 12 ? 12 - text.size() : 1, ' ');
        for (size_t i = 0; i < code.size();) {
            if (isSpace(code[i])) {
                if (text.back() != ' ') text += ' ';
                ++i;
            } else if (code[i] == '?') {
                size_t end = i;
                while (end < code.size() && isSymbolChar(code[end])) ++end;
                text += readable(code.substr(i, end - i), comment);
                i = end;
            } else {
                text += code[i++];
            }
        }
        return text;
    }

    std::string readable(sv name, sv comment) {
        if (!name.starts_with('?')) return std::string(name);
        if (name.starts_with("??_C@_")) {
            const auto it = literals_.find(name);
            return it == literals_.end() ? "`string'" : it->second;
        }
        auto [it, added] = names_.try_emplace(name);
        if (added) it->second = undecorate(name);
        if (!it->second.empty()) return it->second;
        // 日本語を含む名前は変換できない
        const sv fallback = commentName(comment);
        return std::string(fallback.empty() ? name : fallback);
    }

    sv rest_;
    std::wstring sourceKey_;
    std::unordered_map<sv, std::string> literals_;
    std::unordered_map<sv, std::string> names_;
    std::unordered_map<sv, bool> isSource_;
    std::vector<Line> out_;

    bool inSource_ = false;
    int sourceLine_ = 0;
    bool inFunction_ = false;
    sv name_, nameComment_;
    std::vector<Item> items_;
    std::vector<sv> labels_;  // まだ命令が続いていないラベル
    std::unordered_set<sv> used_;
};

}  // namespace

std::vector<Line> parseMsvcListing(std::string_view listing, const std::filesystem::path& source) {
    if (listing.starts_with("\xEF\xBB\xBF")) listing.remove_prefix(3);
    return Parser(listing, source).run();
}

}  // namespace asmview
