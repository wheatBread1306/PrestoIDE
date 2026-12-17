#include "app/asm_lines.h"

#include <algorithm>
#include <numeric>

namespace app {

namespace {
size_t newlines(std::string_view s) { return static_cast<size_t>(std::ranges::count(s, '\n')); }

std::string_view trim(std::string_view s) {
    const size_t a = s.find_first_not_of(" \t\r"), b = s.find_last_not_of(" \t\r");
    return a == std::string_view::npos ? std::string_view{} : s.substr(a, b - a + 1);
}

// 2 つに分けた行のうち、元の行を引き継ぐのは後ろの方か。元と重なる文字が多い方を選び、同じなら前
bool tailKeeps(std::string_view original, std::string_view head, std::string_view tail) {
    original = trim(original);
    head = trim(head);
    tail = trim(tail);
    const auto front = std::ranges::mismatch(original, head).in1 - original.begin();
    const auto back = std::mismatch(original.rbegin(), original.rend(), tail.rbegin(), tail.rend()).first - original.rbegin();
    return back > front;
}
}  // namespace

void LineTrack::reset(std::string text) {
    text_ = std::move(text);
    origin_.resize(newlines(text_) + 1);
    std::iota(origin_.begin(), origin_.end(), 1);
    base_ = text_;
    starts_.assign(1, 0);
    for (size_t i = base_.find('\n'); i != std::string::npos; i = base_.find('\n', i + 1)) starts_.push_back(i + 1);
}

std::string_view LineTrack::originalLine(int origin) const {
    if (origin <= 0 || origin > static_cast<int>(starts_.size())) return {};
    const size_t at = starts_[static_cast<size_t>(origin) - 1];
    return std::string_view(base_).substr(at, base_.find('\n', at) - at);
}

void LineTrack::update(std::string_view now) {
    const std::string_view old = text_;
    if (old == now || origin_.empty()) return;
    size_t start = static_cast<size_t>(std::ranges::mismatch(old, now).in1 - old.begin());
    const size_t shorter = std::min(old.size(), now.size());
    size_t tail = 0;
    while (tail < shorter - start && old[old.size() - 1 - tail] == now[now.size() - 1 - tail]) ++tail;
    // 足しただけ、消しただけのとき、同じ文字が続くと変わった所の取り方が何通りもある。行頭から始まるものを選ぶ
    if (start + tail == shorter && start > 0) {
        const std::string_view longer = old.size() > now.size() ? old : now;
        const size_t length = longer.size() - shorter;
        for (size_t s = start;; --s) {
            if (s == 0 || longer[s - 1] == '\n') {
                tail += start - s;
                start = s;
                break;
            }
            if (longer[s - 1] != longer[s - 1 + length]) break;
        }
    }

    const size_t line = newlines(old.substr(0, start));
    const size_t removed = newlines(old.substr(start, old.size() - tail - start));
    const size_t added = newlines(now.substr(start, now.size() - tail - start));
    if (removed || added) {
        const size_t lineStart = start == 0 ? 0 : old.rfind('\n', start - 1) + 1;
        const bool indentOnly = old.substr(lineStart, start - lineStart).find_first_not_of(" \t") == std::string_view::npos;
        const int first = origin_[line], last = origin_[line + removed];
        std::vector<int> middle(added + 1, 0);
        if (removed == added) {
            std::copy_n(origin_.begin() + static_cast<std::ptrdiff_t>(line), middle.size(), middle.begin());
        } else if (added == 0) {
            middle[0] = indentOnly || first == 0 ? last : first;
        } else if (removed == 0) {
            const std::string_view head = old.substr(lineStart, start - lineStart);
            const std::string_view tailPart = old.substr(start, old.find('\n', start) - start);
            (tailKeeps(originalLine(first), head, tailPart) ? middle.back() : middle.front()) = first;
        } else {
            middle.front() = first;
            middle.back() = last;
        }
        const auto at = origin_.erase(origin_.begin() + static_cast<std::ptrdiff_t>(line),
                                      origin_.begin() + static_cast<std::ptrdiff_t>(line + removed + 1));
        origin_.insert(at, middle.begin(), middle.end());
    }
    text_ = now;
}

int LineTrack::origin(int line) const { return line >= 0 && line < lineCount() ? origin_[static_cast<size_t>(line)] : 0; }

int LineTrack::nearest(int line) const {
    if (origin_.empty()) return 0;
    const int from = std::clamp(line, 0, lineCount() - 1);
    for (int i = from; i < lineCount(); ++i)
        if (origin(i)) return origin(i);
    for (int i = from - 1; i >= 0; --i)
        if (origin(i)) return origin(i);
    return 0;
}

int LineTrack::current(int origin) const {
    const auto it = origin > 0 ? std::ranges::find(origin_, origin) : origin_.end();
    return it == origin_.end() ? -1 : static_cast<int>(it - origin_.begin());
}

}  // namespace app
