// 2 つのテキストの行単位の対応 (差分ビュー用)。改行コードの違いは無視する
#pragma once
#include <string_view>
#include <vector>

namespace editor {

struct DiffHunk {
    int leftStart = 0;   // 左側の開始行 (0 始まり)
    int leftCount = 0;   // 左側の行数 (0 なら純粋な追加)
    int rightStart = 0;  // 右側の開始行 (0 始まり)
    int rightCount = 0;  // 右側の行数 (0 なら純粋な削除)
    bool operator==(const DiffHunk&) const = default;
};

struct DiffResult {
    std::vector<DiffHunk> hunks;
    int leftLines = 0;
    int rightLines = 0;
    bool fallback = false;  // 行数または計算量の上限を超えたため全体を 1 つの変更にした
};

// 行数と計算量の上限 (テストからも参照できる)
inline constexpr int kMaxAlignLines = 20000;
inline constexpr int kMaxAlignEditDistance = 2000;

// leftText と rightText の行単位の差分 (hunk の列) を返す。
// 改行コード (CRLF / LF) の違いは無視する。上限を超えるときは全体を 1 つの変更にする
DiffResult alignLines(std::string_view leftText, std::string_view rightText);

}  // namespace editor
