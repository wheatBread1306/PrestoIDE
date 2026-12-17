// リネームの編集を、書く前と戻す前に確かめる部分 (ウィンドウなし。どのスレッドからでも使える)
#pragma once
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "lsp/client.h"

namespace app {

// C++ の名前として使える形か (予約語かどうかは clangd が見る)
bool isIdentifier(std::string_view s);

// すべての編集が「今の text の中の from を to に替える」だけのものか。1 つでも違えば false。
// 範囲の大きさだけでなく中身まで見るので、行がずれただけの古い編集も見つかる
bool replacesName(std::string_view text, const std::vector<lsp::TextEdit>& edits, std::string_view from, std::string_view to);

// edits を当てた後の内容を元へ戻す編集。edits は replacesName が true のもの
std::vector<lsp::TextEdit> inverseOf(std::vector<lsp::TextEdit> edits, std::string_view from, std::string_view to);

}  // namespace app
