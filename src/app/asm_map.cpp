// アセンブリの行とソースの行の対応 (ウィンドウのない部分)
#include "app/asm_pane.h"

#include <algorithm>
#include <cstdlib>

namespace app {

std::vector<int> rowsForLine(const std::vector<AsmRow>& rows, int sourceLine) {
    std::vector<int> r;
    if (sourceLine <= 0) return r;
    for (size_t i = 0; i < rows.size(); ++i)
        if (rows[i].sourceLine == sourceLine) r.push_back(static_cast<int>(i));
    return r;
}

int bestRow(const std::vector<AsmRow>& rows, int sourceLine, int topRow) {
    int after = 0, before = 0;  // 命令のある行のうち、sourceLine 以降で一番近いものと、前で一番近いもの
    for (const auto& r : rows) {
        if (r.sourceLine <= 0) continue;
        if (r.sourceLine >= sourceLine) after = after ? std::min(after, r.sourceLine) : r.sourceLine;
        else before = std::max(before, r.sourceLine);
    }
    const int line = after ? after : before;
    int best = -1;
    if (line == 0) return best;
    for (size_t i = 0; i < rows.size(); ++i) {
        const int row = static_cast<int>(i);
        if (rows[i].sourceLine == line && (best < 0 || std::abs(row - topRow) < std::abs(best - topRow))) best = row;
    }
    return best;
}

int sourceLineAt(const std::vector<AsmRow>& rows, int row) {
    const int count = static_cast<int>(rows.size());
    if (row < 0 || row >= count) return 0;
    const auto at = [&](int i) -> const AsmRow& { return rows[static_cast<size_t>(i)]; };
    for (int i = row; i >= 0 && !at(i).isFunction; --i)
        if (at(i).sourceLine > 0) return at(i).sourceLine;
    for (int i = row + 1; i < count && !at(i).isFunction; ++i)
        if (at(i).sourceLine > 0) return at(i).sourceLine;
    return 0;
}

std::vector<int> tintIndexes(const std::vector<AsmRow>& rows) {
    int last = 0;
    for (const auto& r : rows) last = std::max(last, r.sourceLine);
    std::vector<int> tints(static_cast<size_t>(last) + 1, -1);
    for (const auto& r : rows)
        if (r.sourceLine > 0) tints[static_cast<size_t>(r.sourceLine)] = 0;
    int next = 0;
    for (int& t : tints)
        if (t == 0) t = next++ % 8;
    return tints;
}

}  // namespace app
