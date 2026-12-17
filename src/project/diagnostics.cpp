// コンパイラ、リンカ、CMake、ninja の出力からエラーと警告を拾う。
// 出力は数万行になりうるので正規表現は使わない。文字コードは行ごとに違う (cl は CP932、ninja は UTF-8)
#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <string_view>
#include <unordered_set>

#include "core/text.h"
#include "project/project.h"

namespace fs = std::filesystem;

namespace project {
namespace {

using sv = std::string_view;

bool isDigit(char c) { return c >= '0' && c <= '9'; }
bool isAlpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

sv trim(sv s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}

bool eat(sv& s, sv prefix) {
    if (!s.starts_with(prefix)) return false;
    s.remove_prefix(prefix.size());
    return true;
}

bool eatBack(sv& s, sv suffix) {
    if (!s.ends_with(suffix)) return false;
    s.remove_suffix(suffix.size());
    return true;
}

bool toNumber(sv s, int& out) {
    if (s.empty() || !isDigit(s.front())) return false;
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), out);
    return ec == std::errc() && end == s.data() + s.size();
}

// 末尾の ":数字" を外す
bool eatTrailingNumber(sv& s, int& out) {
    const size_t colon = s.rfind(':');
    if (colon == sv::npos || !toNumber(s.substr(colon + 1), out)) return false;
    s.remove_suffix(s.size() - colon);
    return true;
}

fs::path absolute(sv file, const fs::path& base) {
    if (file.empty() || file.front() == '<') return {};  // <built-in> など
    return (base / core::pathFromUtf8(file)).lexically_normal().make_preferred();
}

// 「a.cpp(12,34)」を分ける。数字でない括弧 (foo.lib(bar.obj)) は場所ではない
bool parseParenLocation(sv where, const fs::path& base, Diagnostic& d) {
    if (!where.ends_with(')')) return false;
    const size_t open = where.rfind('(');
    if (open == sv::npos || open == 0) return false;
    sv inside = where.substr(open + 1, where.size() - open - 2);
    int line = 0, col = 0;
    if (const size_t comma = inside.find(','); comma != sv::npos) {
        sv rest = inside.substr(comma + 1);
        if (const size_t more = rest.find(','); more != sv::npos) rest = rest.substr(0, more);  // (行,列,行,列) の形
        if (!toNumber(rest, col)) return false;
        inside = inside.substr(0, comma);
    }
    if (!toNumber(inside, line)) return false;
    d.file = absolute(trim(where.substr(0, open)), base);
    d.line = line;
    d.col = col;
    return true;
}

// ファイルに結び付かない「名前: error: 内容」の名前として認めるもの
bool isClangTool(sv name) {
    static constexpr std::array kNames{sv("clang"),   sv("clang++"),  sv("clang-cl"), sv("emcc"),   sv("em++"),    sv("emar"),
                                       sv("wasm-ld"), sv("lld-link"), sv("ld.lld"),   sv("llvm-ar"), sv("wasm-opt")};
    return std::find(kNames.begin(), kNames.end(), name) != kNames.end();
}

// clang / emcc / wasm-ld / ninja の形。「場所: error: 内容」
bool parseClang(sv line, const fs::path& base, Diagnostic& d) {
    struct Word {
        sv text;
        Severity severity;
    };
    static constexpr std::array kWords{Word{": fatal error: ", Severity::Error}, Word{": error: ", Severity::Error},
                                       Word{": warning: ", Severity::Warning}, Word{": note: ", Severity::Note}};
    size_t at = sv::npos;
    const Word* word = nullptr;
    for (const auto& w : kWords) {
        const size_t p = line.find(w.text);
        if (p < at) {
            at = p;
            word = &w;
        }
    }
    if (!word) {
        // Emscripten の JS 側が出す、名前の付かない行
        sv rest = line;
        if (!eat(rest, "error: ") || !rest.starts_with("undefined symbol: ")) return false;
        d.code = "em++";
        d.message = rest;
        return true;
    }
    sv where = line.substr(0, at);
    sv message = trim(line.substr(at + word->text.size()));
    d.severity = word->severity;

    bool hasLocation = false;
    int last = 0, first = 0;
    if (eatTrailingNumber(where, last)) {
        if (eatTrailingNumber(where, first)) {
            d.line = first;
            d.col = last;
        } else {
            d.line = last;
        }
        if (where.empty()) return false;
        d.file = absolute(where, base);
        hasLocation = true;
    } else if (parseParenLocation(trim(where), base, d)) {  // clang-cl の「file(行,列): error: 内容」
        hasLocation = true;
    }
    if (hasLocation) {
        // 末尾の [-Wxxx] を code に移す。-Werror のときは [-Werror,-Wxxx] になる
        const size_t bracket = message.rfind(" [-W");
        if (bracket != sv::npos && message.ends_with(']')) {
            sv flags = message.substr(bracket + 2, message.size() - bracket - 3);
            if (const size_t comma = flags.rfind(','); comma != sv::npos) flags.remove_prefix(comma + 1);
            d.code = flags;
            message = trim(message.substr(0, bracket));
        }
        d.message = message;
        return !d.message.empty();
    }

    if (const size_t slash = where.find_last_of("\\/"); slash != sv::npos) where.remove_prefix(slash + 1);
    eatBack(where, ".exe");
    if (where == "ninja") {
        if (d.severity != Severity::Error) return false;
    } else if (!isClangTool(where)) {
        return false;
    }
    // 「em++: error: '...wasm-ld.exe ...' failed (returned 1)」は、本当の原因が別の行に出ている
    if (message.ends_with(')')) {
        const size_t p = message.rfind(" failed (returned ");
        int code = 0;
        if (p != sv::npos && toNumber(message.substr(p + 18, message.size() - p - 19), code)) return false;
    }
    d.code = where;
    d.message = message;
    return !d.message.empty();
}

// C2065, LNK2019, D9002, RC2135, c101008d
size_t codeLength(sv s) {
    size_t n = 0;
    while (n < s.size() && n < 5 && isAlpha(s[n])) ++n;
    if (n == 0 || n > 4) return 0;
    const size_t letters = n;
    while (n < s.size() && std::isxdigit(static_cast<unsigned char>(s[n]))) ++n;
    if (n - letters < 3 || !isDigit(s[letters])) return 0;
    return n;
}

// cl / link / rc の形。「場所: error C2065: 内容」「場所 : error LNK2019: 内容」
bool parseMsvc(sv line, const fs::path& base, Diagnostic& d) {
    struct Word {
        sv text;
        Severity severity;
    };
    static constexpr std::array kWords{Word{"error ", Severity::Error}, Word{"warning ", Severity::Warning},
                                       Word{"エラー ", Severity::Error}, Word{"警告 ", Severity::Warning}};
    for (const auto& w : kWords) {
        for (size_t at = line.find(w.text); at != sv::npos; at = line.find(w.text, at + 1)) {
            sv rest = line.substr(at + w.text.size());
            const size_t n = codeLength(rest);
            if (!n) continue;
            const sv code = rest.substr(0, n);
            rest = trim(rest.substr(n));
            if (!eat(rest, ":")) continue;

            sv where = line.substr(0, at);
            if (!where.empty() && isAlpha(where.back())) continue;  // "xerror C2065" のような途中の一致
            where = trim(where);
            for (sv extra : {sv("fatal"), sv("general"), sv("致命的な")}) eatBack(where, extra);
            where = trim(where);
            if (!eatBack(where, ":")) {
                // 「cl : コマンド ライン warning D9002 : 内容」
                const size_t colon = where.find(" : ");
                if (colon == sv::npos) continue;
                where = where.substr(0, colon);
            }
            where = trim(where);
            if (where.empty()) continue;

            d.severity = w.severity;
            d.code = code;
            d.message = trim(rest);
            if (parseParenLocation(where, base, d)) return true;
            // 道具の名前だけのものは、付けても役に立たない
            static constexpr std::array kTools{sv("LINK"), sv("link"), sv("cl"),     sv("RC"),     sv("rc"),
                                               sv("c1"),   sv("c1xx"), sv("CVTRES"), sv("mt.exe"), sv("LIB")};
            if (std::find(kTools.begin(), kTools.end(), where) == kTools.end())
                d.message = std::string(where) + ": " + d.message;
            return true;
        }
    }
    // 補足には番号がない
    for (sv note : {sv("note: "), sv("メモ: "), sv("message : ")}) {
        const size_t at = line.find(note);
        if (at == sv::npos || at == 0) continue;
        sv where = trim(line.substr(0, at));
        if (!eatBack(where, ":")) continue;
        if (!parseParenLocation(trim(where), base, d)) continue;
        d.severity = Severity::Note;
        d.message = trim(line.substr(at + note.size()));
        return true;
    }
    return false;
}

// CMake の「CMake Error at ...」の見出し。本文は次の行から続く
bool parseCMakeHeader(sv line, const fs::path& base, Diagnostic& d) {
    if (eat(line, "CMake Error")) d.severity = Severity::Error;
    else if (eat(line, "CMake Warning") || eat(line, "CMake Deprecation Warning")) d.severity = Severity::Warning;
    else return false;
    d.code = "CMake";
    if (line.starts_with(" (")) {  // (deprecated) (author) (dev)
        const size_t close = line.find(')');
        if (close == sv::npos) return false;
        line.remove_prefix(close + 1);
    }
    if (eat(line, ":")) {
        d.message = trim(line);
        return true;
    }
    if (!eat(line, " at ") && !eat(line, " in ")) return false;
    line = trim(line);
    eatBack(line, ":");
    if (line.ends_with(')')) {  // (コマンド名)
        if (const size_t open = line.rfind(" ("); open != sv::npos) line = line.substr(0, open);
    }
    eatTrailingNumber(line, d.line);
    d.file = absolute(line, base);
    return true;
}

}  // namespace

std::vector<Diagnostic> parseDiagnostics(std::string_view output, const fs::path& baseDir) {
    std::vector<Diagnostic> result;
    std::unordered_set<std::string> seen;
    const auto add = [&](Diagnostic d) {
        std::string key = core::toUtf8(d.file.native());
        key += '\n' + std::to_string(d.line) + ':' + std::to_string(d.col) + ':' +
               std::to_string(static_cast<int>(d.severity)) + ':' + d.code + '\n' + d.message;
        if (seen.insert(std::move(key)).second) result.push_back(std::move(d));
    };

    Diagnostic cmake;
    enum class Block { None, Body, CallStack } block = Block::None;
    const auto finishBlock = [&] {
        if (block != Block::None && !cmake.message.empty()) add(std::move(cmake));
        cmake = {};
        block = Block::None;
    };

    while (!output.empty()) {
        const size_t eol = output.find('\n');
        sv raw = output.substr(0, eol);
        output.remove_prefix(eol == sv::npos ? output.size() : eol + 1);
        while (raw.ends_with('\r')) raw.remove_suffix(1);

        const std::string text = core::ensureUtf8(raw);
        const sv line = text;
        if (block != Block::None) {
            const sv body = trim(line);
            if (body.empty()) continue;
            if (line.starts_with("  ")) {
                if (block == Block::Body) {
                    if (!cmake.message.empty()) cmake.message += ' ';
                    cmake.message += body;
                }
                continue;
            }
            if (line.starts_with("Call Stack ")) {
                block = Block::CallStack;
                continue;
            }
            finishBlock();
        }

        Diagnostic d;
        if (line.starts_with("CMake ")) {
            if (parseCMakeHeader(line, baseDir, d)) {
                cmake = std::move(d);
                block = Block::Body;
            }
            continue;
        }
        if (parseClang(line, baseDir, d)) {
            add(std::move(d));
            continue;
        }
        d = {};
        if (parseMsvc(line, baseDir, d)) add(std::move(d));
    }
    finishBlock();
    return result;
}

}  // namespace project
