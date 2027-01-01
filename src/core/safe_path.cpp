#include "core/safe_path.h"

#include <windows.h>
#include <winioctl.h>

#include <algorithm>
#include <string>
#include <vector>

#include "core/text.h"

namespace core {

namespace fs = std::filesystem;

namespace {

constexpr int kMaxLinks = 40;

// FSCTL_GET_REPARSE_POINT の答え (ntifs.h の REPARSE_DATA_BUFFER。SDK の利用者向けのヘッダーには無い)
struct ReparseHeader {
    DWORD tag;
    WORD length, reserved;
    WORD substituteOffset, substituteLength, printOffset, printLength;
};

// \\?\ と \??\ を外した形
std::wstring plain(std::wstring s) {
    std::replace(s.begin(), s.end(), L'/', L'\\');
    if (s.starts_with(L"\\??\\")) s[1] = L'\\';
    if (s.starts_with(L"\\\\?\\")) {
        if (s.size() >= 8 && _wcsnicmp(s.c_str() + 4, L"UNC\\", 4) == 0) s.replace(0, 8, L"\\\\");
        else if (s.size() >= 6 && s[5] == L':') s.erase(0, 4);
    }
    return s;
}

enum class LinkKind { None, Link, Unknown };

// link がリンクなら、その行き先 (相対のシンボリックリンクは相対のまま)
LinkKind readLink(const fs::path& link, fs::path& target, bool& relative) {
    const HANDLE h = CreateFileW(link.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                 FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return LinkKind::Unknown;
    std::vector<BYTE> buffer(MAXIMUM_REPARSE_DATA_BUFFER_SIZE);
    DWORD size = 0;
    const BOOL ok = DeviceIoControl(h, FSCTL_GET_REPARSE_POINT, nullptr, 0, buffer.data(), static_cast<DWORD>(buffer.size()), &size, nullptr);
    CloseHandle(h);
    if (!ok || size < sizeof(ReparseHeader)) return LinkKind::Unknown;
    const auto* header = reinterpret_cast<const ReparseHeader*>(buffer.data());
    // OneDrive の未取得のファイルなど、別の場所を指さないものは普通のファイルとして扱う
    if (!IsReparseTagNameSurrogate(header->tag)) return LinkKind::None;
    size_t names = sizeof(ReparseHeader);
    relative = false;
    if (header->tag == IO_REPARSE_TAG_SYMLINK) {
        if (size < names + sizeof(DWORD)) return LinkKind::Unknown;
        relative = (*reinterpret_cast<const DWORD*>(buffer.data() + names) & 1) != 0;  // SYMLINK_FLAG_RELATIVE
        names += sizeof(DWORD);
    } else if (header->tag != IO_REPARSE_TAG_MOUNT_POINT) {
        return LinkKind::Unknown;
    }
    const size_t begin = names + header->substituteOffset;
    if (begin + header->substituteLength > size) return LinkKind::Unknown;
    const std::wstring name(reinterpret_cast<const wchar_t*>(buffer.data() + begin), header->substituteLength / sizeof(wchar_t));
    if (name.empty()) return LinkKind::Unknown;
    target = relative ? fs::path(name) : fs::path(plain(name));
    return LinkKind::Link;
}

// 開いた後の本当の名前 (8.3 の短い名前は長い名前になる)
std::wstring finalName(const fs::path& p) {
    std::wstring out(32768, L'\0');
    DWORD n = 0;
    const HANDLE h = CreateFileW(p.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                 FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        n = GetFinalPathNameByHandleW(h, out.data(), static_cast<DWORD>(out.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        CloseHandle(h);
    }
    // 対応していないドライブ (一部の RAM ディスクなど) では、長い名前だけを求める
    if (n == 0 || n >= out.size()) n = GetLongPathNameW(p.c_str(), out.data(), static_cast<DWORD>(out.size()));
    if (n == 0 || n >= out.size()) return {};
    out.resize(n);
    return plain(std::move(out));
}

}  // namespace

bool isNetworkPath(const fs::path& path) {
    const std::wstring s = plain(path.wstring());
    // \\?\Volume{...} はこの PC のドライブ
    return s.starts_with(L"\\\\") && _wcsnicmp(s.c_str(), L"\\\\?\\Volume{", 11) != 0;
}

bool isInside(const fs::path& base, const fs::path& path) {
    const std::wstring b = pathKey(base), p = pathKey(path);
    if (b.empty() || !p.starts_with(b)) return false;
    return p.size() == b.size() || b.back() == L'\\' || p[b.size()] == L'\\';  // "C:\a" は "C:\ab" を含まない
}

std::optional<LinkTarget> followLinks(const fs::path& path) {
    std::error_code ec;
    fs::path full = fs::absolute(path, ec).lexically_normal();
    if (ec || full.empty()) return std::nullopt;
    const std::wstring origin = pathKey(full.root_path());  // 同じ共有の中のリンクは、そのままたどる
    for (int links = 0; links <= kMaxLinks; ++links) {
        fs::path current = full.root_path();
        const fs::path rest = full.relative_path();
        bool redirected = false;
        for (auto it = rest.begin(); it != rest.end(); ++it) {
            if (it->empty()) continue;
            const fs::path next = current / *it;
            const DWORD attributes = GetFileAttributesW(next.c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES) {
                const DWORD error = GetLastError();
                if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) return std::nullopt;
                for (; it != rest.end(); ++it)
                    if (!it->empty()) current /= *it;
                return LinkTarget{current, false};
            }
            fs::path target;
            bool relative = false;
            const LinkKind kind = (attributes & FILE_ATTRIBUTE_REPARSE_POINT) ? readLink(next, target, relative) : LinkKind::None;
            if (kind == LinkKind::Unknown) return std::nullopt;
            if (kind == LinkKind::None) {
                current = next;
                continue;
            }
            // "\dir" の形の相対の行き先は、リンクのあるドライブの根から
            if (relative) target = current / target;
            for (auto after = std::next(it); after != rest.end(); ++after)
                if (!after->empty()) target /= *after;
            full = target.lexically_normal();
            if (!full.is_absolute() && !isNetworkPath(full)) return std::nullopt;
            if (isNetworkPath(full) && pathKey(full.root_path()) != origin) return LinkTarget{full, true};
            redirected = true;
            break;
        }
        if (!redirected) return LinkTarget{current, false};
    }
    return std::nullopt;  // 輪になっている
}

bool isDeviceName(std::wstring_view name) {
    name = name.substr(0, name.find(L'.'));
    while (!name.empty() && name.back() == L' ') name.remove_suffix(1);
    const std::wstring s(name);
    for (const wchar_t* device : {L"CON", L"PRN", L"AUX", L"NUL", L"CONIN$", L"CONOUT$", L"CLOCK$"})
        if (_wcsicmp(s.c_str(), device) == 0) return true;
    if (s.size() != 4 || (_wcsnicmp(s.c_str(), L"COM", 3) != 0 && _wcsnicmp(s.c_str(), L"LPT", 3) != 0)) return false;
    return (s[3] >= L'0' && s[3] <= L'9') || s[3] == L'\u00B9' || s[3] == L'\u00B2' || s[3] == L'\u00B3';
}

std::optional<fs::path> resolveUnder(const fs::path& root, std::string_view relative, bool allowDotNames) {
    if (root.empty() || relative.find('\0') != std::string_view::npos) return std::nullopt;
    std::vector<fs::path> parts;
    for (size_t start = 0; start <= relative.size();) {
        const size_t end = std::min(relative.find('/', start), relative.size());
        const std::string_view segment = relative.substr(start, end - start);
        start = end + 1;
        if (segment.empty() || segment == ".") continue;
        if (segment == "..") return std::nullopt;
        if (segment.find_first_of("\\:") != std::string_view::npos) return std::nullopt;
        if (segment.back() == '.' || segment.back() == ' ') return std::nullopt;  // Windows は末尾を無視して開く
        if (!allowDotNames && segment.front() == '.') return std::nullopt;
        const std::wstring wide = toWide(segment);
        if (wide.empty() || isDeviceName(wide)) return std::nullopt;
        parts.emplace_back(wide);
    }

    const auto base = followLinks(root);
    if (!base || base->network) return std::nullopt;
    fs::path full = base->path;
    for (const auto& part : parts) full /= part;
    const auto found = followLinks(full);
    if (!found || found->network || !isInside(base->path, found->path)) return std::nullopt;
    if (GetFileAttributesW(found->path.c_str()) == INVALID_FILE_ATTRIBUTES) return found->path;

    const fs::path realBase = finalName(base->path), real = finalName(found->path);
    if (realBase.empty() || real.empty() || !isInside(realBase, real)) return std::nullopt;
    if (!allowDotNames) {
        const std::wstring b = pathKey(realBase), p = pathKey(real);
        for (const auto& part : fs::path(p.substr(b.size())))
            if (part.wstring().starts_with(L".")) return std::nullopt;
    }
    return real;
}

}  // namespace core
