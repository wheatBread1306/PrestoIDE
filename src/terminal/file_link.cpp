// 出力の中の "path:行:桁" "path(行,桁)" を探す。長い行でも遅くならないように、押した位置の近くだけを見る
#include <algorithm>

#include "terminal/screen.h"

namespace terminal {

namespace {

constexpr size_t kMaxPath = 4096;

bool isDigit(char c) { return c >= '0' && c <= '9'; }
bool isLetter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool isSeparator(char c) { return c == '/' || c == '\\'; }
bool isSpace(char c) { return static_cast<unsigned char>(c) <= ' '; }
bool endsPath(char c) { return isSpace(c) || std::string_view("\"'`()[]{}<>|").find(c) != std::string_view::npos; }

// "S:\" や "S:/" のコロンか
bool isDriveColon(std::string_view s, size_t i) {
    return i >= 1 && i + 1 < s.size() && isLetter(s[i - 1]) && isSeparator(s[i + 1]) &&
           (i == 1 || !(isLetter(s[i - 2]) || isDigit(s[i - 2])));
}

// i から数字を読む。0 と大きすぎるものは失敗
bool readNumber(std::string_view s, size_t& i, int& value) {
    const size_t begin = i;
    int v = 0;
    while (i < s.size() && isDigit(s[i])) {
        if (i - begin >= 9) return false;
        v = v * 10 + (s[i++] - '0');
    }
    if (v == 0) return false;
    value = v;
    return true;
}

// s[k] が ':' か '(' のとき、行番号の部分を読む。end はその次の位置
bool readPosition(std::string_view s, size_t k, FileLink& link) {
    size_t i = k + 1;
    if (!readNumber(s, i, link.line)) return false;
    const char next = s[k] == ':' ? ':' : ',';
    if (i + 1 < s.size() && s[i] == next && isDigit(s[i + 1])) {
        size_t j = i + 1;
        if (readNumber(s, j, link.col)) i = j;
    }
    if (s[k] == '(' && (i >= s.size() || s[i++] != ')')) return false;
    // "foo(2)\x.cpp" や "a.b:12x" の途中を行番号と間違えない
    if (i < s.size() && (isLetter(s[i]) || isDigit(s[i]) || isSeparator(s[i]))) return false;
    link.end = i;
    return true;
}

}  // namespace

std::optional<FileLink> findFileLink(std::string_view text, size_t at) {
    if (at >= text.size()) return std::nullopt;

    // 行頭が絶対パスなら、ここまでは空白や "(x86)" を含んでいても 1 つのパスとみなす
    size_t spacedLimit = 0;
    if (isDriveColon(text, 1)) {
        spacedLimit = 2;
        while (spacedLimit < text.size() && std::string_view(":\"'`<>|").find(text[spacedLimit]) == std::string_view::npos)
            ++spacedLimit;
    }

    const size_t last = std::min(text.size(), at + kMaxPath);
    for (size_t k = at > kMaxPath ? at - kMaxPath : 0; k + 1 < last; ++k) {
        if ((text[k] != ':' && text[k] != '(') || !isDigit(text[k + 1])) continue;
        FileLink link;
        if (!readPosition(text, k, link)) continue;
        const size_t numberEnd = link.end;
        if (numberEnd <= at) {
            k = numberEnd - 1;
            continue;
        }
        const size_t limit = k > kMaxPath ? k - kMaxPath : 0;
        size_t begin = k;
        if (k <= spacedLimit) {
            begin = 0;
        } else {
            while (begin > limit && !endsPath(text[begin - 1]) &&
                   (text[begin - 1] != ':' || isDriveColon(text, begin - 1)))
                --begin;
        }
        const std::string_view path = text.substr(begin, k - begin);
        if (path.empty() || isSpace(path.back()) || isSeparator(path.back()) ||
            path.find_first_of("./\\") == std::string_view::npos)
            continue;
        if (begin > at) return std::nullopt;  // ここから先は、すべて at より右にある
        size_t token = begin;
        while (token > limit && !endsPath(text[token - 1])) --token;
        if (text.substr(token, k - token).find("://") != std::string_view::npos) return std::nullopt;
        link.path = std::string(path);
        link.begin = begin;
        return link;
    }
    return std::nullopt;
}

namespace {

bool startsWithIgnoreCase(std::string_view s, size_t pos, std::string_view prefix) {
    if (pos + prefix.size() > s.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i) {
        char a = s[pos + i];
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
        if (a != prefix[i]) return false;
    }
    return true;
}

bool endsUrl(char c) {
    return isSpace(c) || c == '\x7f' || std::string_view("\"'`<>|{}\\\x7f").find(c) != std::string_view::npos;
}

bool isTrailingPunct(char c) {
    return c == '.' || c == ',' || c == ';' || c == ':' || c == '!' || c == '?' || c == ')' || c == ']';
}

bool hasUnmatchedClose(std::string_view s, char open, char close) {
    int depth = 0;
    for (const char c : s) {
        if (c == open) ++depth;
        else if (c == close) --depth;
    }
    return depth < 0;
}

std::string normalizeUrlHost(std::string_view raw) {
    const size_t sep = raw.find("://");
    if (sep == std::string_view::npos) return std::string(raw);
    std::string scheme(raw.substr(0, sep));
    for (char& c : scheme)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    const std::string_view rest = raw.substr(sep + 3);
    if (rest.starts_with("0.0.0.0")) {
        const size_t after = 7;
        if (after == rest.size() || rest[after] == ':' || rest[after] == '/' || rest[after] == '?' || rest[after] == '#') {
            return scheme + "://localhost" + std::string(rest.substr(after));
        }
    }
    return scheme + "://" + std::string(rest);
}

}  // namespace

std::optional<UrlLink> findUrlLink(std::string_view text, size_t at) {
    if (at >= text.size()) return std::nullopt;
    const size_t startLimit = at > kMaxPath ? at - kMaxPath : 0;
    const size_t endLimit = std::min(text.size(), at + kMaxPath);

    for (size_t i = startLimit; i <= at && i + 7 < endLimit; ++i) {
        size_t schemeLen = 0;
        if (startsWithIgnoreCase(text, i, "https://")) schemeLen = 8;
        else if (startsWithIgnoreCase(text, i, "http://")) schemeLen = 7;
        else continue;

        // 直前が英数字なら別の語の一部なので飛ばす
        if (i > 0 && (isLetter(text[i - 1]) || isDigit(text[i - 1]))) continue;

        size_t end = i + schemeLen;
        while (end < endLimit && !endsUrl(text[end])) ++end;
        while (end > i + schemeLen && isTrailingPunct(text[end - 1])) {
            const char last = text[end - 1];
            const std::string_view cur = text.substr(i, end - i);
            if (last == ')' && !hasUnmatchedClose(cur, '(', ')')) break;
            if (last == ']' && !hasUnmatchedClose(cur, '[', ']')) break;
            --end;
        }
        // ホスト部が空でないか確認 ("http://" や "http:///a" は不可)
        if (end <= i + schemeLen) continue;
        const char firstHost = text[i + schemeLen];
        if (firstHost == '/' || firstHost == '?' || firstHost == '#' || firstHost == ':') continue;

        if (at < end) {
            return UrlLink{normalizeUrlHost(text.substr(i, end - i)), i, end};
        }
        i = end;
    }
    return std::nullopt;
}

std::optional<FileLink> findBarePath(std::string_view text, size_t at, bool asciiOnly) {
    if (at >= text.size() || endsPath(text[at])) return std::nullopt;
    // 全角の括弧と句読点も区切りにする。UTF-8 のまま比べる
    constexpr std::string_view kMarks[] = {"（", "）", "「", "」", "『", "』", "【", "】", "〈", "〉", "《", "》", "＜", "＞",
                                           "、", "。", "，", "．", "：", "；", "！", "？", "　"};
    const auto markEndingAt = [&](size_t i) {
        for (const std::string_view m : kMarks)
            if (i >= m.size() && text.substr(i - m.size(), m.size()) == m) return true;
        return false;
    };
    const auto markStartingAt = [&](size_t i) {
        for (const std::string_view m : kMarks)
            if (text.substr(i).starts_with(m)) return true;
        return false;
    };
    const auto stop = [&](char c) { return endsPath(c) || (asciiOnly && static_cast<unsigned char>(c) >= 0x80); };
    if (stop(text[at])) return std::nullopt;
    size_t begin = at, end = at;
    const size_t limit = at > kMaxPath ? at - kMaxPath : 0;
    while (begin > limit && !stop(text[begin - 1]) && !markEndingAt(begin)) --begin;
    while (end < text.size() && end - begin < kMaxPath && !stop(text[end]) && !markStartingAt(end)) ++end;
    while (begin < end && std::string_view(".,;:!?").find(text[end - 1]) != std::string_view::npos) --end;  // 文末の句読点
    if (begin >= end || at >= end) return std::nullopt;
    const std::string_view path = text.substr(begin, end - begin);
    if (path.find_first_of("./\\") == std::string_view::npos || path.find("://") != std::string_view::npos) return std::nullopt;
    if (isSeparator(path.back())) return std::nullopt;  // フォルダは開かない
    FileLink link;
    link.path = std::string(path);
    link.begin = begin;
    link.end = end;
    return link;
}

}  // namespace terminal
