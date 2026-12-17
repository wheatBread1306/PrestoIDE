#include "app/web_address.h"

namespace app {

namespace {

bool isAsciiSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

bool isAsciiAlpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

bool isAsciiDigit(char c) { return c >= '0' && c <= '9'; }

char lowerChar(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

std::string toLowerAscii(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = lowerChar(c);
    return out;
}

bool equalsIgnoreCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (lowerChar(a[i]) != lowerChar(b[i])) return false;
    return true;
}

std::string_view trimAscii(std::string_view s) {
    while (!s.empty() && isAsciiSpace(s.front())) s.remove_prefix(1);
    while (!s.empty() && isAsciiSpace(s.back())) s.remove_suffix(1);
    return s;
}

bool isValidScheme(std::string_view s) {
    if (s.empty() || !isAsciiAlpha(s.front())) return false;
    for (size_t i = 1; i < s.size(); ++i) {
        const char c = s[i];
        if (!isAsciiAlpha(c) && !isAsciiDigit(c) && c != '+' && c != '-' && c != '.') return false;
    }
    return true;
}

bool isValidPort(std::string_view s) {
    if (s.empty() || s.size() > 5) return false;
    unsigned v = 0;
    for (const char c : s) {
        if (!isAsciiDigit(c)) return false;
        v = v * 10 + static_cast<unsigned>(c - '0');
    }
    return v >= 1 && v <= 65535;
}

bool isIpv4(std::string_view host) {
    int parts = 0;
    size_t i = 0;
    while (i < host.size()) {
        if (parts >= 4) return false;
        const size_t start = i;
        unsigned val = 0;
        while (i < host.size() && isAsciiDigit(host[i])) {
            val = val * 10 + static_cast<unsigned>(host[i] - '0');
            if (val > 255) return false;
            ++i;
        }
        if (i == start || i - start > 3) return false;
        ++parts;
        if (i < host.size()) {
            if (host[i] != '.') return false;
            ++i;
            if (i == host.size()) return false;
        }
    }
    return parts == 4;
}

bool isIpv6Literal(std::string_view host) {
    if (host.size() < 4 || host.front() != '[' || host.back() != ']') return false;
    bool hasColon = false;
    for (size_t i = 1; i + 1 < host.size(); ++i) {
        const char c = host[i];
        const bool hex = isAsciiDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (c == ':') hasColon = true;
        else if (!hex && c != '.') return false;
    }
    return hasColon;
}

bool isDomainHost(std::string_view host) {
    if (host.empty() || host.front() == '.' || host.back() == '.') return false;
    bool hasDot = false;
    char prev = '\0';
    for (const char c : host) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (c == '.') {
            if (prev == '.') return false;
            hasDot = true;
        } else if (u < 0x80 && !isAsciiAlpha(c) && !isAsciiDigit(c) && c != '-' && c != '_') {
            return false;
        }
        prev = c;
    }
    return hasDot;
}

bool isHttpDefaultHost(std::string_view host) {
    return equalsIgnoreCase(host, "localhost") || isIpv4(host) || isIpv6Literal(host);
}

std::string percentEncode(std::string_view s, bool spaceAsPlus) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size());
    for (const char c : s) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (isAsciiAlpha(c) || isAsciiDigit(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(c);
        } else if (spaceAsPlus && c == ' ') {
            out.push_back('+');
        } else {
            out.push_back('%');
            out.push_back(kHex[(u >> 4) & 0xF]);
            out.push_back(kHex[u & 0xF]);
        }
    }
    return out;
}

std::string makeSearchUrl(std::string_view query) {
    return "https://duckduckgo.com/?q=" + percentEncode(query, true);
}

bool hasWhitespace(std::string_view s) {
    for (const char c : s)
        if (isAsciiSpace(c)) return true;
    return false;
}

}  // namespace

std::optional<std::string> resolveWebAddress(std::string_view input) {
    const std::string_view s = trimAscii(input);
    if (s.empty()) return std::nullopt;

    if (equalsIgnoreCase(s, "about:blank")) return std::string("about:blank");

    // 明示的な "scheme://..." の判定
    if (const size_t sep = s.find("://"); sep != std::string_view::npos) {
        const std::string_view scheme = s.substr(0, sep);
        if (isValidScheme(scheme)) {
            const std::string low = toLowerAscii(scheme);
            if (low != "http" && low != "https") return std::nullopt;
            const std::string_view rest = s.substr(sep + 3);
            if (rest.empty() || hasWhitespace(s)) return std::nullopt;
            const size_t hostEnd = rest.find_first_of("/?#");
            if (hostEnd == 0) return std::nullopt;
            return low + "://" + std::string(rest);
        }
    }

    // "scheme:..." (:// なし。file: / javascript: / ms-* / data: / about:* など) を拒否する。
    // ただし host:port や IPv6 "[::1]:8000"、C++ の "::" はスキームとみなさない
    if (!s.starts_with('[')) {
        const size_t colon = s.find(':');
        if (colon != std::string_view::npos) {
            const std::string_view before = s.substr(0, colon);
            const bool isCppScope = colon + 1 < s.size() && s[colon + 1] == ':';
            if (!isCppScope && isValidScheme(before)) {
                const std::string_view after = s.substr(colon + 1);
                const size_t cut = after.find_first_of("/?#");
                const std::string_view portCandidate = cut == std::string_view::npos ? after : after.substr(0, cut);
                const bool isHostPort = !hasWhitespace(s) && isValidPort(portCandidate) &&
                                        (isHttpDefaultHost(before) || isDomainHost(before));
                if (!isHostPort) return std::nullopt;
            }
        }
    }

    // 空白を含む入力は検索語
    if (hasWhitespace(s)) return makeSearchUrl(s);

    // 権限部 (host[:port]) の切り出し
    const size_t authEnd = s.find_first_of("/?#");
    const std::string_view authority = authEnd == std::string_view::npos ? s : s.substr(0, authEnd);
    if (authority.empty()) return makeSearchUrl(s);

    std::string_view host = authority;
    if (authority.front() == '[') {
        const size_t close = authority.find(']');
        if (close == std::string_view::npos) return makeSearchUrl(s);
        host = authority.substr(0, close + 1);
        if (close + 1 < authority.size()) {
            if (authority[close + 1] != ':' || !isValidPort(authority.substr(close + 2))) return makeSearchUrl(s);
        }
    } else if (const size_t colon = authority.rfind(':'); colon != std::string_view::npos) {
        if (!isValidPort(authority.substr(colon + 1))) return makeSearchUrl(s);
        host = authority.substr(0, colon);
    }

    if (isHttpDefaultHost(host)) return "http://" + std::string(s);
    if (isDomainHost(host)) return "https://" + std::string(s);
    return makeSearchUrl(s);
}

bool isAllowedNavigationUrl(std::string_view url) {
    if (equalsIgnoreCase(url, "about:blank")) return true;
    const size_t sep = url.find("://");
    if (sep == std::string_view::npos) return false;
    const std::string_view scheme = url.substr(0, sep);
    return equalsIgnoreCase(scheme, "http") || equalsIgnoreCase(scheme, "https");
}

std::string urlHost(std::string_view url) {
    size_t pos = 0;
    if (url.size() >= 8 && equalsIgnoreCase(url.substr(0, 8), "https://")) pos = 8;
    else if (url.size() >= 7 && equalsIgnoreCase(url.substr(0, 7), "http://")) pos = 7;
    else return {};

    const size_t authEnd = url.find_first_of("/?#", pos);
    std::string_view auth = authEnd == std::string_view::npos ? url.substr(pos) : url.substr(pos, authEnd - pos);
    if (const size_t user = auth.rfind('@'); user != std::string_view::npos) auth.remove_prefix(user + 1);
    if (auth.empty()) return {};
    if (auth.front() == '[') {
        const size_t close = auth.find(']');
        if (close == std::string_view::npos) return {};
        return toLowerAscii(auth.substr(0, close + 1));
    }
    if (const size_t colon = auth.find(':'); colon != std::string_view::npos) auth = auth.substr(0, colon);
    return toLowerAscii(auth);
}

std::string percentEncodePathSegment(std::string_view segment) {
    return percentEncode(segment, false);
}

}  // namespace app
