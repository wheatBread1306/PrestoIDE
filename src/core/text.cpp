#include "core/text.h"

#include <windows.h>

#include <algorithm>

namespace core {

namespace {

std::wstring decode(UINT codePage, DWORD flags, std::string_view s) {
    if (s.empty()) return {};
    const int len = static_cast<int>(s.size());
    const int n = MultiByteToWideChar(codePage, flags, s.data(), len, nullptr, 0);
    std::wstring out(static_cast<size_t>(std::max(n, 0)), L'\0');
    if (n > 0) MultiByteToWideChar(codePage, flags, s.data(), len, out.data(), n);
    return out;
}

bool isLetter(wchar_t c) { return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z'); }

// 区切りを '\' に揃え、\\?\C:\a は C:\a に、\\?\UNC\server\a は \\server\a にする
std::wstring plainPath(const std::filesystem::path& p) {
    std::wstring s = p.wstring();
    std::replace(s.begin(), s.end(), L'/', L'\\');
    if (s.starts_with(L"\\\\?\\")) {
        if (s.size() >= 8 && CompareStringOrdinal(s.data() + 4, 4, L"UNC\\", 4, TRUE) == CSTR_EQUAL) s.replace(0, 8, L"\\\\");
        else if (s.size() >= 6 && isLetter(s[4]) && s[5] == L':') s.erase(0, 4);
    }
    return s;
}

void upperDrive(std::wstring& s) {
    if (s.size() >= 2 && s[1] == L':' && s[0] >= L'a' && s[0] <= L'z') s[0] = static_cast<wchar_t>(s[0] - L'a' + L'A');
}

int hexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string percentDecode(std::string_view s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) {
            const int hi = hexDigit(s[i + 1]), lo = hexDigit(s[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out += static_cast<char>(hi * 16 + lo);
                i += 2;
                continue;
            }
        }
        out += s[i];
    }
    return out;
}

}  // namespace

std::wstring toWide(std::string_view utf8) { return decode(CP_UTF8, 0, utf8); }

std::string toUtf8(std::wstring_view wide) {
    if (wide.empty()) return {};
    const int len = static_cast<int>(wide.size());
    const int n = WideCharToMultiByte(CP_UTF8, 0, wide.data(), len, nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(std::max(n, 0)), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, wide.data(), len, out.data(), n, nullptr, nullptr);
    return out;
}

std::string pathUtf8(const std::filesystem::path& p) {
    std::wstring s = p.wstring();
    std::replace(s.begin(), s.end(), L'/', L'\\');
    return toUtf8(s);
}

std::filesystem::path pathFromUtf8(std::string_view s) { return std::filesystem::path(toWide(s)); }

std::string pathToUri(const std::filesystem::path& p) {
    std::error_code ec;
    std::wstring wide = plainPath(p.is_absolute() ? p : std::filesystem::absolute(p, ec));
    upperDrive(wide);
    std::string s = toUtf8(wide);
    std::replace(s.begin(), s.end(), '\\', '/');

    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out = s.starts_with("//") ? "file:" : "file:///";  // UNC は //server の部分がそのまま使える
    for (const char c : s) {
        const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                           std::string_view("-._~/:").find(c) != std::string_view::npos;
        if (plain) {
            out += c;
        } else {
            const auto b = static_cast<unsigned char>(c);
            out += '%';
            out += kHex[b >> 4];
            out += kHex[b & 15];
        }
    }
    return out;
}

std::filesystem::path uriToPath(std::string_view uri) {
    if (uri.size() < 5 || CompareStringOrdinal(toWide(uri.substr(0, 5)).c_str(), -1, L"file:", -1, TRUE) != CSTR_EQUAL) return {};
    uri.remove_prefix(5);
    uri = uri.substr(0, uri.find_first_of("?#"));

    std::string host;
    if (uri.starts_with("//")) {
        uri.remove_prefix(2);
        const size_t slash = std::min(uri.find('/'), uri.size());
        host = percentDecode(uri.substr(0, slash));
        uri.remove_prefix(slash);
    }
    std::wstring s = toWide(percentDecode(uri));
    if (s.find(L'\0') != std::wstring::npos) return {};
    std::replace(s.begin(), s.end(), L'/', L'\\');
    if (!host.empty() && host != "localhost") {
        s = L"\\\\" + toWide(host) + s;
    } else if (s.size() >= 3 && s[0] == L'\\' && isLetter(s[1]) && s[2] == L':') {
        s.erase(0, 1);
        upperDrive(s);
    }
    return std::filesystem::path(std::move(s));
}

std::wstring pathKey(const std::filesystem::path& p) {
    std::filesystem::path normal = std::filesystem::path(plainPath(p)).lexically_normal();
    if (!normal.has_filename() && normal.has_relative_path()) normal = normal.parent_path();  // 末尾の区切り
    const std::wstring s = normal.wstring();
    if (s.empty()) return s;
    const int n = static_cast<int>(s.size());
    std::wstring out(s.size(), L'\0');
    if (!LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, s.data(), n, out.data(), n, nullptr, nullptr, 0)) return s;
    return out;
}

bool samePath(const std::filesystem::path& a, const std::filesystem::path& b) { return pathKey(a) == pathKey(b); }

std::string ensureUtf8(std::string_view bytes) {
    if (bytes.empty() || !decode(CP_UTF8, MB_ERR_INVALID_CHARS, bytes).empty()) return std::string(bytes);
    return toUtf8(decode(CP_ACP, 0, bytes));
}

}  // namespace core
