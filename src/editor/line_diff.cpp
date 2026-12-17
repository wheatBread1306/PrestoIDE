#include "editor/line_diff.h"

#include <algorithm>
#include <span>

namespace editor {
namespace {

constexpr int kMaxDiffLines = 8000;
constexpr int kMaxEditDistance = 1000;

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

std::vector<LineChange> fallbackChange(int prefix, int oldLen, int newLen) {
    if (newLen == 0) return {{prefix, 1, ChangeKind::Deleted}};
    if (oldLen == 0) return {{prefix, newLen, ChangeKind::Added}};
    return {{prefix, newLen, ChangeKind::Modified}};
}

}  // namespace

std::vector<LineChange> diffLines(std::string_view oldText, std::string_view newText) {
    const auto oldLines = splitLines(oldText);
    const auto newLines = splitLines(newText);

    size_t prefix = 0;
    while (prefix < oldLines.size() && prefix < newLines.size() && oldLines[prefix] == newLines[prefix]) ++prefix;

    size_t oldEnd = oldLines.size();
    size_t newEnd = newLines.size();
    while (oldEnd > prefix && newEnd > prefix && oldLines[oldEnd - 1] == newLines[newEnd - 1]) {
        --oldEnd;
        --newEnd;
    }

    const int n = static_cast<int>(oldEnd - prefix);
    const int m = static_cast<int>(newEnd - prefix);
    const int base = static_cast<int>(prefix);
    if (n == 0 && m == 0) return {};
    if (n == 0 || m == 0 || n + m > kMaxDiffLines) return fallbackChange(base, n, m);

    const std::span<const std::string_view> a(oldLines.data() + prefix, static_cast<size_t>(n));
    const std::span<const std::string_view> b(newLines.data() + prefix, static_cast<size_t>(m));

    // Myers の最短編集スクリプト
    const int maxD = std::min(n + m, kMaxEditDistance);
    const int offset = maxD;
    std::vector<int> v(static_cast<size_t>(2 * maxD + 1), 0);
    std::vector<std::vector<int>> trace;
    trace.reserve(static_cast<size_t>(maxD + 1));

    int foundD = -1;
    for (int d = 0; d <= maxD; ++d) {
        trace.push_back(v);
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
    if (foundD < 0) return fallbackChange(base, n, m);

    enum class Op : unsigned char { Equal, Delete, Insert };
    std::vector<Op> ops;
    ops.reserve(static_cast<size_t>(n + m));
    int x = n, y = m;
    for (int d = foundD; d > 0; --d) {
        const auto& prev = trace[static_cast<size_t>(d)];
        const int k = x - y;
        const int prevK =
            (k == -d || (k != d && prev[static_cast<size_t>(offset + k - 1)] < prev[static_cast<size_t>(offset + k + 1)])) ? k + 1 : k - 1;
        const int prevX = prev[static_cast<size_t>(offset + prevK)];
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

    std::vector<LineChange> result;
    int newLine = base;
    for (size_t i = 0; i < ops.size();) {
        if (ops[i] == Op::Equal) {
            ++newLine;
            ++i;
            continue;
        }
        int dels = 0, ins = 0;
        while (i < ops.size() && ops[i] != Op::Equal) {
            if (ops[i] == Op::Delete) ++dels;
            else ++ins;
            ++i;
        }
        const int start = newLine;
        newLine += ins;
        if (dels > 0 && ins == 0) {
            result.push_back({start, 1, ChangeKind::Deleted});
        } else if (dels == 0 && ins > 0) {
            result.push_back({start, ins, ChangeKind::Added});
        } else {
            const int mod = std::min(dels, ins);
            result.push_back({start, mod, ChangeKind::Modified});
            if (ins > mod) result.push_back({start + mod, ins - mod, ChangeKind::Added});
        }
    }
    return result;
}

std::vector<std::optional<ChangeKind>> gutterMarks(const std::vector<LineChange>& changes, int lineCount) {
    std::vector<std::optional<ChangeKind>> marks;
    if (lineCount <= 0) return marks;
    marks.assign(static_cast<size_t>(lineCount), std::nullopt);
    for (const auto& ch : changes) {
        if (ch.kind == ChangeKind::Deleted) {
            const int line = std::clamp(ch.line, 0, lineCount - 1);
            if (!marks[static_cast<size_t>(line)]) marks[static_cast<size_t>(line)] = ChangeKind::Deleted;
            continue;
        }
        const int end = std::min(ch.line + std::max(ch.count, 1), lineCount);
        for (int line = std::max(ch.line, 0); line < end; ++line) marks[static_cast<size_t>(line)] = ch.kind;
    }
    return marks;
}

}  // namespace editor
