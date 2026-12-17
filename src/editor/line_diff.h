// 2 つのテキストの行単位の差分 (Git の HEAD との比較用)。改行コードの違いは無視する
#pragma once
#include <string_view>
#include <vector>

namespace editor {

enum class ChangeKind { Added, Modified, Deleted };

struct LineChange {
    int line = 0;   // 0 始まり。新しいテキストでの行番号 (Deleted は削除が起きた位置)
    int count = 1;  // 連続する行数 (Deleted は 1)
    ChangeKind kind = ChangeKind::Modified;
    bool operator==(const LineChange&) const = default;
};

// oldText から newText への行の追加・変更・削除を返す。
// 行数や差が大きすぎるときは 1 つの変更にまとめる
std::vector<LineChange> diffLines(std::string_view oldText, std::string_view newText);

}  // namespace editor
