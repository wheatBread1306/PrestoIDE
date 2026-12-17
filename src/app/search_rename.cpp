#include "app/search_rename.h"

#include <algorithm>
#include <tuple>

namespace app {

namespace {

bool nameByte(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || static_cast<unsigned char>(c) >= 0x80;
}

}  // namespace

bool isIdentifier(std::string_view s) { return !s.empty() && !(s[0] >= '0' && s[0] <= '9') && std::ranges::all_of(s, nameByte); }

bool replacesName(std::string_view text, const std::vector<lsp::TextEdit>& edits, std::string_view from, std::string_view to) {
    std::vector<size_t> lines{0};
    for (size_t i = text.find('\n'); i != std::string_view::npos; i = text.find('\n', i + 1)) lines.push_back(i + 1);
    return std::ranges::all_of(edits, [&](const lsp::TextEdit& e) {
        const lsp::Pos a = e.range.start, b = e.range.end;
        if (e.text != to || a.line < 0 || a.col < 0 || a.line != b.line || static_cast<size_t>(a.line) >= lines.size()) return false;
        if (b.col - a.col != static_cast<int>(from.size())) return false;
        const size_t at = lines[static_cast<size_t>(a.line)] + static_cast<size_t>(a.col), end = at + from.size();
        if (end > text.size() || text.substr(at, from.size()) != from) return false;
        return (at == 0 || !nameByte(text[at - 1])) && (end == text.size() || !nameByte(text[end]));  // 長い名前の一部ではない
    });
}

std::vector<lsp::TextEdit> inverseOf(std::vector<lsp::TextEdit> edits, std::string_view from, std::string_view to) {
    std::ranges::sort(edits, {}, [](const lsp::TextEdit& e) { return std::tuple(e.range.start.line, e.range.start.col); });
    const int grown = static_cast<int>(to.size()) - static_cast<int>(from.size());
    int line = -1, shift = 0;
    for (auto& e : edits) {
        if (e.range.start.line != line) {
            line = e.range.start.line;
            shift = 0;
        }
        e.range.start.col += shift;  // 同じ行の前の書き換えの分だけずれる
        e.range.end.col = e.range.start.col + static_cast<int>(to.size());
        e.text = from;
        shift += grown;
    }
    return edits;
}

}  // namespace app
