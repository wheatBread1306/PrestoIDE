#include "ui/fuzzy.h"

#include <algorithm>
#include <cstdint>
#include <string>

namespace ui {
namespace {

template <class C>
C foldCase(C c) { return c >= 'A' && c <= 'Z' ? static_cast<C>(c - 'A' + 'a') : c; }

template <class C>
bool isWordStart(std::basic_string_view<C> t, size_t i) {
    if (i == 0) return true;
    const C prev = t[i - 1], c = t[i];
    const auto upper = [](C x) { return x >= 'A' && x <= 'Z'; };
    for (const char sep : {'_', '/', '\\', '.', '-', ' ', ':', '(', '<', ','}) {
        if (prev == static_cast<C>(sep)) return c != static_cast<C>(sep);
    }
    if (!upper(c)) return false;
    return !upper(prev) || (i + 1 < t.size() && t[i + 1] >= 'a' && t[i + 1] <= 'z');  // "HTTPServer" の S も先頭
}

// 単語の先頭から始まるかたまりだけをつないで query になるか。
// ビット j は「先頭 j 文字まで一致した」を表す
template <class C>
bool matchesWordStarts(std::basic_string_view<C> q, std::basic_string_view<C> t) {
    if (q.size() > 63) return false;
    uint64_t any = 1, justBefore = 0;
    for (size_t i = 0; i < t.size(); ++i) {
        uint64_t same = 0;
        for (size_t j = 0; j < q.size(); ++j) {
            if (foldCase(q[j]) == foldCase(t[i])) same |= uint64_t{1} << j;
        }
        const uint64_t from = justBefore | (isWordStart(t, i) ? any : 0);
        justBefore = (from & same) << 1;
        any |= justBefore;
    }
    return (any >> q.size()) & 1;
}

template <class C>
int scoreText(std::basic_string_view<C> q, std::basic_string_view<C> t) {
    size_t matched = 0;
    for (size_t i = 0; i < t.size() && matched < q.size(); ++i) {
        if (foldCase(t[i]) == foldCase(q[matched])) ++matched;
    }
    if (matched < q.size()) return -1;

    const auto same = [](C a, C b) { return foldCase(a) == foldCase(b); };
    bool inside = false, atStart = false, exactCase = false;
    for (auto it = t.begin(); (it = std::search(it, t.end(), q.begin(), q.end(), same)) != t.end(); ++it) {
        inside = true;
        const bool start = isWordStart(t, static_cast<size_t>(it - t.begin()));
        const bool exact = std::equal(q.begin(), q.end(), it);
        if (start && !atStart) {
            atStart = true;
            exactCase = exact;
        } else if (start == atStart) {
            exactCase = exactCase || exact;
        }
    }
    int kind = 1;
    if (inside && t.size() == q.size()) {
        kind = 6;
    } else if (inside && std::equal(q.begin(), q.end(), t.begin(), same)) {
        kind = 5;
        exactCase = std::equal(q.begin(), q.end(), t.begin());
    } else if (atStart) {
        kind = 4;
    } else if (matchesWordStarts(q, t)) {
        kind = 3;
    } else if (inside) {
        kind = 2;
    }
    const int length = static_cast<int>(std::min<size_t>(t.size(), 4000));
    return kind * 10000 - length * 2 + (exactCase ? 1 : 0);
}

// 日本語などを 1 バイトずつ飛び飛びに一致させないよう、文字の単位に直す
std::u32string decodeUtf8(std::string_view s) {
    std::u32string out;
    out.reserve(s.size());
    for (const char ch : s) {
        const auto b = static_cast<unsigned char>(ch);
        if ((b & 0xC0) == 0x80 && !out.empty() && out.back() >= 0x80) {
            out.back() = (out.back() << 6) | b;  // 比べるだけなので、正確な番号でなくてよい
        } else {
            out.push_back(b);
        }
    }
    return out;
}

}  // namespace

int fuzzyScore(std::string_view query, std::string_view text) {
    if (query.empty()) return 0;
    if (std::all_of(query.begin(), query.end(), [](char c) { return static_cast<unsigned char>(c) < 0x80; })) {
        return scoreText(query, text);
    }
    const std::u32string q = decodeUtf8(query), t = decodeUtf8(text);
    return scoreText(std::u32string_view(q), std::u32string_view(t));
}

}  // namespace ui
