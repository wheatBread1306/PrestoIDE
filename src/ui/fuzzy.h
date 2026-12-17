// 絞り込みの点数。大文字小文字を区別せず、query の文字が順に現れれば一致
#pragma once
#include <string_view>

namespace ui {

// 一致しなければ -1。空の query は 0。
// 完全一致 > 前方一致 > 単語の先頭 ("_" "/" "." の後、camelCase の大文字) の並び > 途中の連続 > 飛び飛び の順に高い。
// 同じ種類なら短い text が高い。大文字小文字まで同じなら少し高い
int fuzzyScore(std::string_view query, std::string_view text);

}  // namespace ui
