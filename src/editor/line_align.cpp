#include "editor/line_align.h"

#include <algorithm>
#include <span>

namespace editor {
namespace {

std::vector<std::string_view> splitLines(std::string_view s) {
    std::vector<std::string_view> r;
    size_t pos = 0;
    while (pos < s.size()) {
        const size_t nl = s.find('\n', pos);
        std::string_view line = nl == std::string_view::npos ? s.substr(pos) : s.substr(pos, nl - pos);
        if (line.ends_with('\r')) line.remove_suffix(1);
        r.push_back(line);
        if (nl == std::string_view::npos) break;
        pos = nl + 1;
    }
    return r;
}

DiffResult makeFallback(int leftTotal, int rightTotal) {
    DiffResult res;
    res.leftLines = leftTotal;
    res.rightLines = rightTotal;
    res.fallback = true;
    if (leftTotal > 0 || rightTotal > 0) {
        res.hunks.push_back({0, leftTotal, 0, rightTotal});
    }
    return res;
}

}  // namespace

DiffResult alignLines(std::string_view leftText, std::string_view rightText) {
    const auto left = splitLines(leftText);
    const auto right = splitLines(rightText);

    DiffResult res;
    res.leftLines = static_cast<int>(left.size());
    res.rightLines = static_cast<int>(right.size());

    // 先頭と末尾の共通部分を省く
    size_t prefix = 0;
    while (prefix < left.size() && prefix < right.size() && left[prefix] == right[prefix]) ++prefix;

    size_t leftEnd = left.size();
    size_t rightEnd = right.size();
    while (leftEnd > prefix && rightEnd > prefix && left[leftEnd - 1] == right[rightEnd - 1]) {
        --leftEnd;
        --rightEnd;
    }

    const int n = static_cast<int>(leftEnd - prefix);
    const int m = static_cast<int>(rightEnd - prefix);
    const int base = static_cast<int>(prefix);
    if (n == 0 && m == 0) return res;

    // どちらかが空、または行数上限を超えるとき
    if (res.leftLines > kMaxAlignLines || res.rightLines > kMaxAlignLines) {
        return makeFallback(res.leftLines, res.rightLines);
    }
    if (n == 0 || m == 0) {
        res.hunks.push_back({base, n, base, m});
        return res;
    }
    if (n + m > kMaxAlignLines) {
        return makeFallback(res.leftLines, res.rightLines);
    }

    const std::span<const std::string_view> a(left.data() + prefix, static_cast<size_t>(n));
    const std::span<const std::string_view> b(right.data() + prefix, static_cast<size_t>(m));

    // Myers の最短編集スクリプト。各 d では [-d, d] のみ保存してメモリを抑える
    const int maxD = std::min(n + m, kMaxAlignEditDistance);
    const int offset = maxD;
    std::vector<int> v(static_cast<size_t>(2 * maxD + 1), 0);
    std::vector<std::vector<int>> trace;
    trace.reserve(static_cast<size_t>(maxD + 1));

    int foundD = -1;
    for (int d = 0; d <= maxD; ++d) {
        // ステップ d の開始時点の v[-d..d] を保存
        const size_t width = static_cast<size_t>(2 * d + 1);
        std::vector<int> snap(width);
        const auto startIt = v.begin() + (offset - d);
        std::copy_n(startIt, width, snap.begin());
        trace.push_back(std::move(snap));

        for (int k = -d; k <= d; k += 2) {
            int x = 0;
            if (k == -d || (k != d && v[static_cast<size_t>(offset + k - 1)] < v[static_cast<size_t>(offset + k + 1)])) {
                x = v[static_cast<size_t>(offset + k + 1)];
            } else {
                x = v[static_cast<size_t>(offset + k - 1)] + 1;
            }
            int y = x - k;
            while (x < n && y < m && a[static_cast<size_t>(x)] == b[static_cast<size_t>(y)]) {
                ++x;
                ++y;
            }
            v[static_cast<size_t>(offset + k)] = x;
            if (x >= n && y >= m) {
                foundD = d;
                break;
            }
        }
        if (foundD >= 0) break;
    }

    if (foundD < 0) return makeFallback(res.leftLines, res.rightLines);

    enum class Op : unsigned char { Equal, Delete, Insert };
    std::vector<Op> ops;
    ops.reserve(static_cast<size_t>(n + m));
    int x = n, y = m;
    for (int d = foundD; d > 0; --d) {
        const auto& prev = trace[static_cast<size_t>(d)];
        const int k = x - y;
        const auto prevAt = [&](int idx) { return prev[static_cast<size_t>(idx + d)]; };
        const int prevK = (k == -d || (k != d && prevAt(k - 1) < prevAt(k + 1))) ? k + 1 : k - 1;
        const int prevX = prevAt(prevK);
        const int prevY = prevX - prevK;
        while (x > prevX && y > prevY) {
            ops.push_back(Op::Equal);
            --x;
            --y;
        }
        if (x == prevX) {
            ops.push_back(Op::Insert);
            --y;
        } else {
            ops.push_back(Op::Delete);
            --x;
        }
    }
    while (x > 0 && y > 0) {
        ops.push_back(Op::Equal);
        --x;
        --y;
    }
    std::ranges::reverse(ops);

    int leftLine = base;
    int rightLine = base;
    for (size_t i = 0; i < ops.size();) {
        if (ops[i] == Op::Equal) {
            ++leftLine;
            ++rightLine;
            ++i;
            continue;
        }
        const int lStart = leftLine;
        const int rStart = rightLine;
        int dels = 0, ins = 0;
        while (i < ops.size() && ops[i] != Op::Equal) {
            if (ops[i] == Op::Delete) {
                ++dels;
                ++leftLine;
            } else {
                ++ins;
                ++rightLine;
            }
            ++i;
        }
        res.hunks.push_back({lStart, dels, rStart, ins});
    }
    return res;
}

}  // namespace editor
