#include "app/code_logic.h"

#include <algorithm>
#include <tuple>

#include "core/text.h"
#include "ui/fuzzy.h"

namespace app {

namespace theme = ui::theme;

namespace {

bool digit(char c) { return c >= '0' && c <= '9'; }
// UTF-8 の 2 バイト目以降も名前の続きとして扱う
bool wordChar(char c) { return digit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || static_cast<unsigned char>(c) >= 0x80; }

// #include の行なら、囲みの始まり (< か ") の位置。まだ打っていなければ npos
std::optional<size_t> includeStart(std::string_view s) {
    const auto skip = [&](size_t at) { return std::min(s.find_first_not_of(" \t", at), s.size()); };
    size_t at = skip(0);
    if (at >= s.size() || s[at] != '#') return std::nullopt;
    at = skip(at + 1);
    constexpr std::string_view word = "include";
    if (s.substr(at, word.size()) != word) return std::nullopt;
    at = skip(at + word.size());
    if (at >= s.size()) return std::string_view::npos;
    return s[at] == '<' || s[at] == '"' ? std::optional(at) : std::nullopt;
}

// 行の終わりが、補完を出してよい普通のコードの中か (コメント、文字列、数値の中でない)
bool endsInCode(std::string_view s) {
    for (size_t i = 0; i < s.size();) {
        const char c = s[i];
        if (s.substr(i, 2) == "//") return false;
        if (s.substr(i, 2) == "/*") {
            const size_t end = s.find("*/", i + 2);
            if (end == std::string_view::npos) return false;
            i = end + 2;
        } else if (c == '"' || c == '\'') {
            for (++i; i < s.size() && s[i] != c; ++i)
                if (s[i] == '\\') ++i;
            if (i >= s.size()) return false;
            ++i;
        } else if (digit(c)) {  // 1.5e-3、0xFF、1'000 をひとまとまりに
            while (i < s.size() && (wordChar(s[i]) || s[i] == '.' || (s[i] == '\'' && i + 1 < s.size() && wordChar(s[i + 1])))) ++i;
            if (i >= s.size()) return false;
        } else if (wordChar(c)) {
            while (i < s.size() && wordChar(s[i])) ++i;
        } else {
            ++i;
        }
    }
    return true;
}

// ui::fuzzyScore は「種類 (1〜6) × 10000 から長さの分を引いた値」なので、切り上げると種類だけになる。
// 4 つにまとめる: 完全一致 > 前方一致 > 語の頭の一致 (3 と 4) > その他 (1 と 2)
int matchKind(int score) {
    const int kind = (score + 9999) / 10000;
    return kind >= 5 ? kind : kind >= 3 ? 3 : 1;
}

}  // namespace

std::vector<int> filterCompletions(const std::vector<lsp::CompletionItem>& items, std::string_view prefix) {
    std::vector<std::pair<int, int>> scored;
    for (size_t i = 0; i < items.size(); ++i)
        if (const int score = ui::fuzzyScore(prefix, items[i].filterText); score >= 0) scored.emplace_back(matchKind(score), static_cast<int>(i));
    std::ranges::stable_sort(scored, std::ranges::greater{}, &std::pair<int, int>::first);
    std::vector<int> r;
    r.reserve(scored.size());
    for (const auto& s : scored) r.push_back(s.second);
    return r;
}

std::optional<char> completionTrigger(std::string_view before) {
    if (before.empty()) return std::nullopt;
    const char last = before.back();
    if (const auto start = includeStart(before)) {
        if (*start == std::string_view::npos) return std::nullopt;
        const bool opening = *start + 1 == before.size();
        return opening || last == '/' ? std::optional(last) : std::nullopt;
    }
    if (!endsInCode(before)) return std::nullopt;
    if (last == '.') return before.ends_with("..") ? std::nullopt : std::optional('.');
    if (before.ends_with("->")) return '>';
    if (before.ends_with("::")) return ':';
    const bool starts = wordChar(last) && static_cast<unsigned char>(last) < 0x80 && (before.size() == 1 || !wordChar(before[before.size() - 2]));
    return starts ? std::optional('\0') : std::nullopt;
}

std::optional<ui::Color> tokenColor(const lsp::SemanticToken& t) {
    static constexpr std::pair<std::string_view, ui::Color> table[] = {
        {"function", theme::function},   {"method", theme::function},       {"property", theme::member},
        {"enumMember", theme::member},   {"class", theme::type},            {"struct", theme::type},
        {"interface", theme::type},      {"enum", theme::type},             {"type", theme::type},
        {"typeParameter", theme::type},  {"concept", theme::type},          {"namespace", theme::nameSpace},
        {"macro", theme::macro},         {"parameter", theme::parameter},   {"comment", theme::comment},  // comment は #if で無効な所
    };
    for (const auto& [name, color] : table)
        if (t.type == name) return color;
    return std::nullopt;
}

std::vector<editor::TextColor> semanticColors(const std::vector<lsp::SemanticToken>& tokens,
                                              const std::function<std::string(int)>& cppLine) {
    std::vector<editor::TextColor> colors;
    colors.reserve(tokens.size());
    for (const auto& t : tokens) {
        const auto color = tokenColor(t);
        if (!color || *color == theme::code) continue;  // 地の文字と同じ色は塗らなくてよい
        // auto は型として届くが、キーワードの色のままにする
        if (cppLine && t.length == 4 && *color == theme::type) {
            const std::string line = cppLine(t.line);
            if (static_cast<size_t>(t.col) < line.size() && line.compare(static_cast<size_t>(t.col), 4, "auto") == 0) continue;
        }
        colors.push_back({t.line, t.col, t.length, *color});
    }
    return colors;
}

std::string plainText(std::string_view markdown) {
    std::string out;
    bool code = false, blank = false;
    const auto add = [&](std::string_view line) {
        if (!out.empty()) out += blank ? "\n\n" : "\n";
        blank = false;
        out += line;
    };
    for (size_t at = 0; at < markdown.size();) {
        const size_t end = std::min(markdown.find('\n', at), markdown.size());
        std::string_view line = markdown.substr(at, end - at);
        at = end + 1;
        if (line.ends_with('\r')) line.remove_suffix(1);
        if (line.starts_with("```")) {
            code = !code;
            continue;
        }
        if (line.find_first_not_of(" \t") == std::string_view::npos) {
            if (code && !out.empty()) {
                if (blank) out += '\n';
                out += '\n';
                blank = false;
            } else {
                blank = true;
            }
            continue;
        }
        if (code) {
            add(line);
            continue;
        }
        if (line == "---") continue;
        if (const size_t n = line.find_first_not_of('#'); n > 0 && n <= 6 && line[n] == ' ') line.remove_prefix(n + 1);
        std::string plain;
        for (size_t i = 0; i < line.size(); ++i) {
            if (line[i] == '`') continue;
            if (line.substr(i, 2) == "**") {
                ++i;
                continue;
            }
            plain += line[i];
        }
        add(plain);
    }
    while (out.ends_with('\n')) out.pop_back();
    return out;
}

std::vector<ProblemRow> mergeProblems(const std::vector<std::pair<std::filesystem::path, std::vector<lsp::Diagnostic>>>& clangd,
                                      const std::vector<project::Diagnostic>& build) {
    struct Keyed {
        ProblemRow row;
        std::wstring path, name;
        int rank = 0;
    };
    std::vector<Keyed> list;
    const auto add = [&](ProblemRow row) {
        Keyed k;
        k.path = core::pathKey(row.file);
        k.name = std::filesystem::path(k.path).filename().wstring();
        k.rank = std::min(static_cast<int>(row.severity), static_cast<int>(lsp::Severity::Info));
        k.row = std::move(row);
        list.push_back(std::move(k));
    };
    for (const auto& [file, diagnostics] : clangd)
        for (const auto& d : diagnostics) {
            if (d.severity >= lsp::Severity::Info && d.source != "clang-tidy") continue;
            add({file, d.range.start.line + 1, d.range.start.col + 1, d.severity, d.message, d.code, false});
        }
    const size_t fromClangd = list.size();
    for (const auto& b : build) {
        if (b.severity == project::Severity::Note) continue;
        const auto severity = b.severity == project::Severity::Error ? lsp::Severity::Error : lsp::Severity::Warning;
        const std::wstring key = core::pathKey(b.file);
        const bool known = !b.file.empty() && std::any_of(list.begin(), list.begin() + static_cast<std::ptrdiff_t>(fromClangd), [&](const Keyed& k) {
            return k.row.line == b.line && k.row.severity == severity && k.path == key;
        });
        if (!known) add({b.file, b.line, b.col, severity, b.message, b.code, true});
    }
    std::ranges::stable_sort(list, [](const Keyed& a, const Keyed& b) {
        return std::tie(a.rank, a.name, a.path, a.row.line, a.row.col) < std::tie(b.rank, b.name, b.path, b.row.line, b.row.col);
    });
    std::vector<ProblemRow> r;
    r.reserve(list.size());
    for (auto& k : list) r.push_back(std::move(k.row));
    return r;
}

}  // namespace app
