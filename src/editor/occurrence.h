// 同じ文字列ハイライトの条件判定 (ウィンドウに依存しない純粋な関数)
#pragma once
#include <cstddef>
#include <optional>
#include <string_view>

namespace editor {

inline constexpr size_t kMaxOccurrenceChars = 200;
inline constexpr size_t kMaxOccurrenceDocBytes = 8 * 1024 * 1024;
inline constexpr size_t kMaxOccurrenceMatches = 10000;

struct OccurrenceQuery {
    bool valid = false;
    bool wholeWord = false;
};

// 選択文字列と、同じ行の選択直前・直後のバイトから、ハイライト対象かと単語一致かを決める。
// 空白だけ、改行を含む、複数選択、200 文字超は valid = false
OccurrenceQuery classifyOccurrenceSelection(std::string_view selected, int selectionCount, std::optional<char> prevChar,
                                            std::optional<char> nextChar);

}  // namespace editor
