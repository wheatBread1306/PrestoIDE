#include "project/cleanup.h"

#include <windows.h>

#include <algorithm>
#include <format>
#include <optional>
#include <string_view>
#include <system_error>

#include "core/files.h"
#include "core/text.h"

namespace project {

namespace fs = std::filesystem;

namespace {

std::string errorText(DWORD code) {
    return core::ensureUtf8(std::system_category().message(static_cast<int>(code))) + " (" + std::to_string(code) + ")";
}

fs::path normalizeAbsolute(const fs::path& p) {
    if (p.empty()) return {};
    std::error_code ec;
    fs::path abs = p.is_absolute() ? p : fs::absolute(p, ec);
    if (ec) abs = p;
    abs = abs.lexically_normal().make_preferred();
    if (!abs.has_filename() && abs.has_relative_path()) abs = abs.parent_path();
    return abs;
}

// 260 文字を超えるパスでも Win32 API が動くように \\?\ を付ける
std::wstring extendedPath(const fs::path& p) {
    std::wstring s = normalizeAbsolute(p).wstring();
    if (s.empty()) return s;
    if (!s.starts_with(L"\\\\?\\")) {
        if (s.starts_with(L"\\\\")) s = L"\\\\?\\UNC\\" + s.substr(2);
        else if (s.size() >= 2 && s[1] == L':') s = L"\\\\?\\" + s;
    }
    while (s.size() > 7 && s.ends_with(L'\\')) s.pop_back();
    return s;
}

bool isStrictDescendant(const std::wstring& ancestorKey, const std::wstring& childKey) {
    if (ancestorKey.empty() || childKey.size() <= ancestorKey.size()) return false;
    if (!childKey.starts_with(ancestorKey)) return false;
    return ancestorKey.ends_with(L'\\') || childKey[ancestorKey.size()] == L'\\';
}

bool startsWithNoCase(std::wstring_view s, std::wstring_view prefix) {
    if (s.size() < prefix.size()) return false;
    return CompareStringOrdinal(s.data(), static_cast<int>(prefix.size()), prefix.data(), static_cast<int>(prefix.size()), TRUE) ==
           CSTR_EQUAL;
}

bool endsWithNoCase(std::wstring_view s, std::wstring_view suffix) {
    if (s.size() < suffix.size()) return false;
    return CompareStringOrdinal(s.data() + (s.size() - suffix.size()), static_cast<int>(suffix.size()), suffix.data(),
                                static_cast<int>(suffix.size()), TRUE) == CSTR_EQUAL;
}

// CMakeCache.txt の CMAKE_HOME_DIRECTORY。ファイルが無ければ nullopt、書かれていなければ空パス
std::optional<fs::path> readCmakeHomeDir(const fs::path& dir) {
    const std::wstring ext = extendedPath(dir / L"CMakeCache.txt");
    const DWORD attr = GetFileAttributesW(ext.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) return std::nullopt;
    if (attr & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) return fs::path{};

    const auto text = core::readFile(fs::path(ext));
    if (!text) return fs::path{};
    size_t pos = 0;
    while (pos < text->size()) {
        const size_t eol = std::min(text->find('\n', pos), text->size());
        std::string_view line(text->data() + pos, eol - pos);
        if (line.ends_with('\r')) line.remove_suffix(1);
        if (line.starts_with("CMAKE_HOME_DIRECTORY:")) {
            const size_t eq = line.find('=');
            if (eq != std::string_view::npos) return core::pathFromUtf8(line.substr(eq + 1));
        }
        pos = eol + 1;
    }
    return fs::path{};
}

uint64_t joinSize(DWORD high, DWORD low) {
    return (static_cast<uint64_t>(high) << 32) | static_cast<uint64_t>(low);
}

uint64_t measureExtended(const std::wstring& ext) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(ext.c_str(), GetFileExInfoStandard, &data)) return 0;
    if (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) return 0;
    if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return joinSize(data.nFileSizeHigh, data.nFileSizeLow);

    WIN32_FIND_DATAW fd{};
    const std::wstring pattern = ext.ends_with(L'\\') ? ext + L"*" : ext + L"\\*";
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    uint64_t total = 0;
    do {
        const std::wstring_view name(fd.cFileName);
        if (name == L"." || name == L"..") continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            const std::wstring child = ext.ends_with(L'\\') ? ext + fd.cFileName : ext + L"\\" + fd.cFileName;
            total += measureExtended(child);
        } else {
            total += joinSize(fd.nFileSizeHigh, fd.nFileSizeLow);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return total;
}

void clearReadOnly(const std::wstring& ext, DWORD attr) {
    if (attr & FILE_ATTRIBUTE_READONLY) {
        SetFileAttributesW(ext.c_str(), attr & ~static_cast<DWORD>(FILE_ATTRIBUTE_READONLY));
    }
}

void removeExtended(const fs::path& displayPath, const std::wstring& ext, CleanupResult& result) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(ext.c_str(), GetFileExInfoStandard, &data)) {
        const DWORD err = GetLastError();
        if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) {
            result.failures.push_back({displayPath, errorText(err)});
        }
        return;
    }
    const DWORD attr = data.dwFileAttributes;
    if (attr & FILE_ATTRIBUTE_REPARSE_POINT) {
        clearReadOnly(ext, attr);
        const BOOL ok = (attr & FILE_ATTRIBUTE_DIRECTORY) ? RemoveDirectoryW(ext.c_str()) : DeleteFileW(ext.c_str());
        if (!ok) {
            const DWORD err = GetLastError();
            if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) {
                result.failures.push_back({displayPath, errorText(err)});
            }
        }
        return;
    }
    if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        const uint64_t size = joinSize(data.nFileSizeHigh, data.nFileSizeLow);
        clearReadOnly(ext, attr);
        if (DeleteFileW(ext.c_str())) {
            result.freedBytes += size;
        } else {
            const DWORD err = GetLastError();
            if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) {
                result.failures.push_back({displayPath, errorText(err)});
            }
        }
        return;
    }

    const size_t failuresBefore = result.failures.size();
    WIN32_FIND_DATAW fd{};
    const std::wstring pattern = ext.ends_with(L'\\') ? ext + L"*" : ext + L"\\*";
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND && err != ERROR_NO_MORE_FILES) {
            result.failures.push_back({displayPath, errorText(err)});
            return;
        }
    } else {
        do {
            const std::wstring_view name(fd.cFileName);
            if (name == L"." || name == L"..") continue;
            const std::wstring childExt = ext.ends_with(L'\\') ? ext + fd.cFileName : ext + L"\\" + fd.cFileName;
            removeExtended(displayPath / fd.cFileName, childExt, result);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }

    clearReadOnly(ext, attr);
    if (!RemoveDirectoryW(ext.c_str())) {
        const DWORD err = GetLastError();
        if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) {
            if (err != ERROR_DIR_NOT_EMPTY || result.failures.size() == failuresBefore) {
                result.failures.push_back({displayPath, errorText(err)});
            }
        }
    }
}

// "<pid>-..." の先頭の PID を読む。数字で始まらなければ nullopt
std::optional<DWORD> leadingPid(std::wstring_view name) {
    size_t n = 0;
    uint64_t value = 0;
    while (n < name.size() && name[n] >= L'0' && name[n] <= L'9') {
        value = value * 10 + static_cast<uint64_t>(name[n] - L'0');
        if (value > 0xFFFFFFFFull) return std::nullopt;
        ++n;
    }
    if (n == 0 || value == 0) return std::nullopt;
    if (n < name.size() && name[n] != L'-') return std::nullopt;
    return static_cast<DWORD>(value);
}

bool isProcessAlive(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return GetLastError() == ERROR_ACCESS_DENIED;
    DWORD code = 0;
    const bool alive = GetExitCodeProcess(h, &code) != 0 && code == STILL_ACTIVE;
    CloseHandle(h);
    return alive;
}

bool pathExists(const fs::path& p) {
    return GetFileAttributesW(extendedPath(p).c_str()) != INVALID_FILE_ATTRIBUTES;
}

struct AppCacheItem {
    fs::path path;
    bool selfAsm = false;  // 自分の PID の asm/<pid>-*。使用中ならエラーにせず飛ばす
};

std::vector<AppCacheItem> collectAppCacheItems(const fs::path& dataDir, bool skipSelfAsm) {
    std::vector<AppCacheItem> items;
    if (dataDir.empty()) return items;
    const fs::path base = normalizeAbsolute(dataDir);
    const DWORD selfPid = GetCurrentProcessId();

    for (const wchar_t* name : {L"builds", L"single", L"toolchain-msvc.json"}) {
        const fs::path p = base / name;
        if (pathExists(p)) items.push_back({p, false});
    }

    const fs::path asmDir = base / L"asm";
    const std::wstring asmExt = extendedPath(asmDir);
    const DWORD asmAttr = GetFileAttributesW(asmExt.c_str());
    if (asmAttr != INVALID_FILE_ATTRIBUTES && (asmAttr & FILE_ATTRIBUTE_DIRECTORY) && !(asmAttr & FILE_ATTRIBUTE_REPARSE_POINT)) {
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW((asmExt + L"\\*").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                const std::wstring_view name(fd.cFileName);
                if (name == L"." || name == L"..") continue;
                const auto pid = leadingPid(name);
                if (pid) {
                    if (*pid != selfPid && isProcessAlive(*pid)) continue;
                    if (*pid == selfPid && skipSelfAsm) continue;
                }
                items.push_back({asmDir / fd.cFileName, pid && *pid == selfPid});
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }

    const fs::path stateDir = base / L"state";
    const std::wstring stateExt = extendedPath(stateDir);
    const DWORD stateAttr = GetFileAttributesW(stateExt.c_str());
    if (stateAttr != INVALID_FILE_ATTRIBUTES && (stateAttr & FILE_ATTRIBUTE_DIRECTORY) && !(stateAttr & FILE_ATTRIBUTE_REPARSE_POINT)) {
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW((stateExt + L"\\*").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                const std::wstring_view name(fd.cFileName);
                if (name == L"." || name == L"..") continue;
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                if (endsWithNoCase(name, L".json") &&
                    (startsWithNoCase(name, L"configure-") || startsWithNoCase(name, L"diagnostics-"))) {
                    items.push_back({stateDir / fd.cFileName, false});
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }
    return items;
}

}  // namespace

bool removableBuildDir(const fs::path& root, const fs::path& source, const fs::path& dir) {
    if (root.empty() || source.empty() || dir.empty()) return false;
    const fs::path rootAbs = normalizeAbsolute(root);
    const fs::path sourceAbs = normalizeAbsolute(source);
    const fs::path dirAbs = normalizeAbsolute(dir);

    const std::wstring rootKey = core::pathKey(rootAbs);
    const std::wstring sourceKey = core::pathKey(sourceAbs);
    const std::wstring dirKey = core::pathKey(dirAbs);

    // root の本当の子孫であること (root 自身、親、外、C:\a vs C:\ab は不可)
    if (!isStrictDescendant(rootKey, dirKey)) return false;

    // source 自身や source を含むフォルダは不可
    if (dirKey == sourceKey || isStrictDescendant(dirKey, sourceKey)) return false;

    // root から dir までの相対パスを 1 階層ずつ辿り、.git と再解析ポイントを弾く
    const fs::path rel = dirAbs.lexically_relative(rootAbs);
    if (rel.empty()) return false;
    fs::path cur = rootAbs;
    size_t depth = 0;
    for (const fs::path& part : rel) {
        const std::wstring name = part.wstring();
        if (name.empty() || name == L"." || name == L"..") return false;
        if (_wcsicmp(name.c_str(), L".git") == 0) return false;
        cur /= part;
        const DWORD attr = GetFileAttributesW(extendedPath(cur).c_str());
        if (attr == INVALID_FILE_ATTRIBUTES) return false;
        if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) return false;
        if (attr & FILE_ATTRIBUTE_REPARSE_POINT) return false;
        ++depth;
    }

    // プリセットがソースの入ったフォルダをビルド先にしていたら、ソースごと消えるので断る
    if (GetFileAttributesW(extendedPath(dirAbs / L"CMakeLists.txt").c_str()) != INVALID_FILE_ATTRIBUTES) return false;

    const bool isAuto = depth == 1 && startsWithNoCase(rel.wstring(), core::kBuildDirPrefix);
    const auto home = readCmakeHomeDir(dirAbs);
    if (isAuto) {
        // 自動ビルド先は CMakeCache.txt が無いか、あっても CMAKE_HOME_DIRECTORY が source を指すこと
        return !home.has_value() || (!home->empty() && core::samePath(*home, sourceAbs));
    }
    // プリセットのビルド先は CMakeCache.txt があり、CMAKE_HOME_DIRECTORY が source を指すこと
    return home.has_value() && !home->empty() && core::samePath(*home, sourceAbs);
}

uint64_t measurePathBytes(const fs::path& path) {
    if (path.empty()) return 0;
    return measureExtended(extendedPath(path));
}

uint64_t measurePathsBytes(const std::vector<fs::path>& paths) {
    uint64_t total = 0;
    for (const auto& p : paths) total += measurePathBytes(p);
    return total;
}

void removePathTree(const fs::path& path, CleanupResult& result) {
    if (path.empty()) return;
    removeExtended(path, extendedPath(path), result);
}

CleanupPlan planAppCacheCleanup(const fs::path& dataDir, bool skipSelfAsm) {
    CleanupPlan plan;
    for (const auto& item : collectAppCacheItems(dataDir, skipSelfAsm)) {
        plan.bytes += measurePathBytes(item.path);
        plan.targets.push_back(item.path);
    }
    return plan;
}

CleanupResult cleanAppCache(const fs::path& dataDir, bool skipSelfAsm) {
    CleanupResult result;
    for (const auto& item : collectAppCacheItems(dataDir, skipSelfAsm)) {
        if (item.selfAsm) {
            // 自分の PID の asm フォルダが使用中なら飛ばす (失敗扱いにしない)
            CleanupResult sub;
            removePathTree(item.path, sub);
            result.freedBytes += sub.freedBytes;
        } else {
            removePathTree(item.path, result);
        }
    }
    // asm フォルダが空になっていれば、フォルダ自体も片付ける (他プロセスの分が残っていれば何もしない)
    const fs::path asmDir = normalizeAbsolute(dataDir) / L"asm";
    const std::wstring asmExt = extendedPath(asmDir);
    const DWORD attr = GetFileAttributesW(asmExt.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) && !(attr & FILE_ATTRIBUTE_REPARSE_POINT)) {
        RemoveDirectoryW(asmExt.c_str());
    }
    return result;
}

std::string formatBytes(uint64_t bytes) {
    if (bytes < 1024) return std::to_string(bytes) + " B";
    const double kb = static_cast<double>(bytes) / 1024.0;
    if (kb < 1024.0) return std::format("{:.1f} KB", kb);
    const double mb = kb / 1024.0;
    if (mb < 1024.0) return std::format("{:.1f} MB", mb);
    const double gb = mb / 1024.0;
    return std::format("{:.2f} GB", gb);
}

}  // namespace project
