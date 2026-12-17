// 2 つのテキストの行単位の差分 (Git の HEAD との比較用)。改行コードの違いは無視する
#pragma once
#include <optional>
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

// 行番号の隣 (ガター) に出す印のために、変更を行ごとの種類に直す。
// 戻り値は lineCount 個で、変更のない行は nullopt。同じ行に重なったときは Added / Modified を Deleted より優先する。Deleted は削除位置の行 (範囲外なら最終行) に付く。lineCount が 0 以下なら空
std::vector<std::optional<ChangeKind>> gutterMarks(const std::vector<LineChange>& changes, int lineCount);

}  // namespace editor
