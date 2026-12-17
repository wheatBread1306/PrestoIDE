#include "editor/occurrence.h"

#include <cctype>

namespace editor {
namespace {

bool isWordByte(char c) {
    const auto u = static_cast<unsigned char>(c);
    return std::isalnum(u) != 0 || c == '_' || u >= 0x80;
}

}  // namespace

OccurrenceQuery classifyOccurrenceSelection(std::string_view selected, int selectionCount, std::optional<char> prevChar,
                                            std::optional<char> nextChar) {
    if (selectionCount != 1 || selected.empty()) return {};

    size_t chars = 0;
    bool hasNonSpace = false;
    bool allWord = true;
    for (const char c : selected) {
        if (c == '\n' || c == '\r') return {};
        const auto u = static_cast<unsigned char>(c);
        if ((u & 0xC0) != 0x80) {
            ++chars;
            if (chars > kMaxOccurrenceChars) return {};
        }
        if (c != ' ' && c != '\t') hasNonSpace = true;
        if (!isWordByte(c)) allWord = false;
    }
    if (!hasNonSpace) return {};

    const bool whole = allWord && (!prevChar || !isWordByte(*prevChar)) && (!nextChar || !isWordByte(*nextChar));
    return {true, whole};
}

}  // namespace editor
