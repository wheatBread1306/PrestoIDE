// #include がネットワークやデバイスを開かないようにする判定。
// 共有フォルダーのパスは、開くだけで利用者の資格情報 (NTLM) がその相手に送られるので、ファイルに触る前に断る
#pragma once
#include <windows.h>
#include <winioctl.h>

#include <algorithm>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace hlsl {

// 共有フォルダーとデバイス (\\server、//server、\\?\、\\.\、\??\)。文字だけで調べる
inline bool remotePrefix(std::wstring_view path) {
    path.remove_prefix(std::min(path.find_first_not_of(L" \t\""), path.size()));
    const auto sep = [](wchar_t c) { return c == L'\\' || c == L'/'; };
    return (path.size() >= 2 && sep(path[0]) && sep(path[1])) || (path.size() >= 3 && sep(path[0]) && path[1] == L'?' && path[2] == L'?');
}

// "\\server\share"。共有フォルダーのパスでなければ (デバイスも) 空
inline std::wstring shareOf(std::wstring_view path) {
    std::wstring s(path);
    std::replace(s.begin(), s.end(), L'/', L'\\');
    if (!s.starts_with(L"\\\\") || s.size() < 3 || s[2] == L'?' || s[2] == L'.' || s[2] == L'\\') return {};
    const size_t server = s.find(L'\\', 2);
    if (server == std::wstring::npos || server + 1 >= s.size()) return {};
    return s.substr(0, s.find(L'\\', server + 1));
}

// path が share の中か (share が空なら、どれも違う)
inline bool insideShare(std::wstring_view path, std::wstring_view share) {
    const std::wstring own = shareOf(path);
    return !share.empty() && !own.empty() &&
           CompareStringOrdinal(own.data(), static_cast<int>(own.size()), share.data(), static_cast<int>(share.size()), TRUE) == CSTR_EQUAL;
}

namespace detail {

struct Link {
    std::wstring target;  // 空なら、追ってはいけない
    bool relative = false;
};

// path の再解析ポイントがシンボリックリンクかジャンクションなら行き先を返す。ほか (クラウドの仮ファイルなど) は nullopt
inline std::optional<Link> readLink(const std::filesystem::path& path) {
    const HANDLE h = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                 FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return Link{};
    alignas(8) unsigned char buf[MAXIMUM_REPARSE_DATA_BUFFER_SIZE];
    DWORD n = 0;
    const BOOL ok = DeviceIoControl(h, FSCTL_GET_REPARSE_POINT, nullptr, 0, buf, sizeof buf, &n, nullptr);
    CloseHandle(h);
    if (!ok || n < 16) return Link{};
    // REPARSE_DATA_BUFFER: tag(4) len(2) reserved(2)、名前の位置と長さ (2 バイトずつ 4 つ)、(symlink だけ flags(4))、名前
    const auto u16 = [&](size_t at) { return static_cast<size_t>(buf[at] | (buf[at + 1] << 8)); };
    const DWORD tag = static_cast<DWORD>(u16(0) | (u16(2) << 16));
    if (tag != IO_REPARSE_TAG_SYMLINK && tag != IO_REPARSE_TAG_MOUNT_POINT) return std::nullopt;
    const bool symlink = tag == IO_REPARSE_TAG_SYMLINK;
    const size_t base = symlink ? 20 : 16, offset = u16(8), length = u16(10);
    if (base + offset + length > n) return Link{};
    std::wstring target(reinterpret_cast<const wchar_t*>(buf + base + offset), length / sizeof(wchar_t));
    if (symlink && (buf[16] & 1)) return Link{std::move(target), true};
    if (target.starts_with(L"\\??\\Volume{")) return std::nullopt;  // 手元のボリュームのマウント
    if (target.starts_with(L"\\??\\UNC\\")) return Link{L"\\\\" + target.substr(8)};
    if (target.starts_with(L"\\??\\") && target.size() > 5 && target[5] == L':') return Link{target.substr(4)};
    return Link{};
}

inline std::wstring fullPath(const std::wstring& path) {  // 文字だけの変換 (ファイルには触らない)
    std::wstring out(32768, L'\0');
    const DWORD n = GetFullPathNameW(path.c_str(), static_cast<DWORD>(out.size()), out.data(), nullptr);
    out.resize(n < out.size() ? n : 0);
    return out;
}

}  // namespace detail

// raw (現在のフォルダーからの相対でもよい) を開いても、share (調べているファイルのある共有。手元なら空) 以外の
// ネットワークやデバイスに届かないか。リンクは、行き先を開かずに 1 段ずつ読んで調べる
inline bool safeToOpen(std::wstring_view raw, std::wstring_view share) {
    namespace fs = std::filesystem;
    if (remotePrefix(raw) && !insideShare(raw, share)) return false;
    std::wstring path(raw);
    for (int links = 0; links < 32; ++links) {
        const std::wstring full = detail::fullPath(path);
        if (full.empty() || (remotePrefix(full) && !insideShare(full, share))) return false;
        const fs::path whole(full);
        const fs::path rest = whole.relative_path();
        fs::path current = whole.root_path();
        bool again = false;
        for (auto it = rest.begin(); it != rest.end() && !again; ++it) {
            current /= *it;
            const DWORD a = GetFileAttributesW(current.c_str());
            if (a == INVALID_FILE_ATTRIBUTES) break;  // 無いものは開けない
            if (!(a & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
            const auto link = detail::readLink(current);
            if (!link) continue;
            if (link->target.empty()) return false;
            fs::path next = link->relative && !remotePrefix(link->target) ? current.parent_path() / link->target : fs::path(link->target);
            for (auto tail = std::next(it); tail != rest.end(); ++tail) next /= *tail;
            path = next.wstring();
            if (remotePrefix(path) && !insideShare(path, share)) return false;
            again = true;
        }
        if (!again) return true;
    }
    return false;  // リンクが回っている
}

}  // namespace hlsl
