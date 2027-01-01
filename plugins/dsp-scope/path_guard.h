// MCP (--mcp) で受け取るパスの検査。呼ぶのは AI なので、そのまま使わない。画面 (worker.h) では使わない
//
// - UNC とデバイスのパスは、ファイルに触る前に断る (名前を書くだけで NTLM の資格情報が送られることがある)
// - リンクとジャンクションは、たどらずに行き先を読んでから進む (行き先がネットワークなら、そこで断る)
// - 読み込むプラグインは、許したフォルダーの中のものだけ (LoadLibrary はそのコードを動かす)
// - WAV の読み書きも同じ。書くのは起動したフォルダーと --allow の中だけで (標準の VST3 フォルダーは除く)、リンクを通して書かない
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <knownfolders.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <winioctl.h>

#include <cstring>
#include <string>
#include <vector>

#include "vst3_processor.h"

namespace scope::guard {

inline constexpr const char* kNetworkError = "Network and device paths are not allowed. Use a file on a local drive";

inline std::wstring widen(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n : 0), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

inline bool isDrivePath(const std::wstring& p) {
    return p.size() >= 3 && ((p[0] >= L'A' && p[0] <= L'Z') || (p[0] >= L'a' && p[0] <= L'z')) && p[1] == L':' && p[2] == L'\\';
}

inline std::wstring currentDir() {
    wchar_t buf[MAX_PATH]{};
    const DWORD n = GetCurrentDirectoryW(MAX_PATH, buf);
    return n > 0 && n < MAX_PATH ? std::wstring(buf, n) : std::wstring();
}

// 文字列だけで調べて、ドライブ名から始まるフルパスにする。ファイルには触らない
inline bool toDrivePath(std::wstring in, const std::wstring& cwd, std::wstring& out, std::string& err) {
    if (in.empty()) {
        err = "The path is empty";
        return false;
    }
    for (auto& c : in) {
        if (c < 0x20 || (c >= 0x7F && c <= 0x9F)) {
            err = "The path contains a control character";
            return false;
        }
        if (c == L'/') c = L'\\';
    }
    if (in.rfind(L"\\\\", 0) == 0 || in.rfind(L"\\??\\", 0) == 0) {
        err = kNetworkError;
        return false;
    }
    const size_t colon = in.find(L':');
    if (colon != std::wstring::npos && (!isDrivePath(in) || in.find(L':', 2) != std::wstring::npos)) {
        err = "Use a full path such as C:\\folder\\file. A ':' is allowed only after the drive letter";
        return false;
    }
    if (colon == std::wstring::npos) {  // 相対パス。カレントディレクトリから
        if (!isDrivePath(cwd)) {
            err = "Use a full path such as C:\\folder\\file";
            return false;
        }
        in = in[0] == L'\\' ? cwd.substr(0, 2) + in : cwd + L"\\" + in;
    }
    wchar_t buf[MAX_PATH]{};
    const DWORD n = GetFullPathNameW(in.c_str(), MAX_PATH, buf, nullptr);
    if (n == 0 || n >= MAX_PATH) {
        err = "The path is too long";
        return false;
    }
    out.assign(buf, n);
    // NUL や CON は \\.\NUL に変わる
    if (!isDrivePath(out) || out.find(L':', 2) != std::wstring::npos) {
        err = kNetworkError;
        return false;
    }
    return true;
}

// リンクの行き先 (置き換え名) を、たどれるパスにする。ローカルでなければ false
// volume は、ドライブ名を持たないボリュームへのマウント (そのまま通ってよい)
inline bool linkTarget(const std::wstring& name, bool relative, const std::wstring& parent, std::wstring& out, bool& volume,
                       std::string& err) {
    volume = false;
    if (relative) {
        const std::wstring joined = !name.empty() && name[0] == L'\\' ? parent.substr(0, 2) + name : parent + L"\\" + name;
        return toDrivePath(joined, {}, out, err);
    }
    if (name.rfind(L"\\??\\", 0) == 0) {
        const std::wstring rest = name.substr(4);
        if (rest.rfind(L"Volume{", 0) == 0) {
            volume = true;
            return true;
        }
        if (isDrivePath(rest)) return toDrivePath(rest, {}, out, err);
    }
    err = kNetworkError;
    return false;
}

// path (toDrivePath 済み) の途中のリンクをすべて置き換える。ないファイルは、ある所まで調べる
inline bool followLinks(std::wstring& path, std::string& err) {
    const char* unchecked = "Could not check the path";
    for (int hop = 0; hop < 32; ++hop) {
        // subst のドライブは行き先に置き換える (行き先が UNC のこともある)
        wchar_t dev[1024]{};
        const std::wstring drive = path.substr(0, 2);
        if (QueryDosDeviceW(drive.c_str(), dev, 1024) && std::wstring(dev).rfind(L"\\??\\", 0) == 0) {
            std::wstring to;
            bool volume = false;
            if (!linkTarget(dev, false, {}, to, volume, err)) return false;
            if (!volume) {
                if (!toDrivePath(to + path.substr(2), {}, path, err)) return false;
                continue;
            }
        }
        bool replaced = false;
        for (size_t end = 3; end < path.size() && !replaced;) {
            size_t next = path.find(L'\\', end);
            if (next == std::wstring::npos) next = path.size();
            const std::wstring part = path.substr(0, next);
            end = next + 1;
            const DWORD attr = GetFileAttributesW(part.c_str());
            if (attr == INVALID_FILE_ATTRIBUTES) {
                const DWORD e = GetLastError();
                if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) return true;
                err = unchecked;
                return false;
            }
            if (!(attr & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
            const HANDLE h = CreateFileW(part.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                         FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
            if (h == INVALID_HANDLE_VALUE) {
                err = unchecked;
                return false;
            }
            std::vector<unsigned char> b(MAXIMUM_REPARSE_DATA_BUFFER_SIZE);
            DWORD got = 0;
            const BOOL ok = DeviceIoControl(h, FSCTL_GET_REPARSE_POINT, nullptr, 0, b.data(), static_cast<DWORD>(b.size()), &got, nullptr);
            CloseHandle(h);
            if (!ok || got < 8) {
                err = unchecked;
                return false;
            }
            ULONG tag = 0;
            std::memcpy(&tag, b.data(), 4);
            if (!IsReparseTagNameSurrogate(tag)) continue;  // OneDrive などの、別の場所を指さないもの
            if (tag != IO_REPARSE_TAG_SYMLINK && tag != IO_REPARSE_TAG_MOUNT_POINT) {
                err = unchecked;
                return false;
            }
            const bool symlink = tag == IO_REPARSE_TAG_SYMLINK;
            USHORT offset = 0, length = 0;
            std::memcpy(&offset, b.data() + 8, 2);
            std::memcpy(&length, b.data() + 10, 2);
            ULONG flags = 0;
            if (symlink) std::memcpy(&flags, b.data() + 16, 4);
            const size_t at = (symlink ? 20u : 16u) + offset;
            if (at + length > got) {
                err = unchecked;
                return false;
            }
            std::wstring name(length / 2, L'\0');
            std::memcpy(name.data(), b.data() + at, name.size() * 2);
            std::wstring to;
            bool volume = false;
            const size_t slash = part.find_last_of(L'\\');
            if (!linkTarget(name, (flags & 1) != 0, part.substr(0, slash), to, volume, err)) return false;
            if (volume) continue;
            if (!toDrivePath(to + path.substr(next), {}, path, err)) return false;
            replaced = true;
        }
        if (!replaced) return true;
    }
    err = "The path has too many links";
    return false;
}

inline bool isRemoteDrive(const std::wstring& path) { return GetDriveTypeW(path.substr(0, 3).c_str()) == DRIVE_REMOTE; }

// 長い名前と実際の大文字小文字にする。followLinks の後で呼ぶ。ないものや開けないものは false
inline bool finalPath(const std::wstring& path, std::wstring& out) {
    const HANDLE h = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                 FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    wchar_t buf[MAX_PATH + 8]{};
    const DWORD n = GetFinalPathNameByHandleW(h, buf, MAX_PATH + 8, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    CloseHandle(h);
    if (n == 0 || n >= MAX_PATH + 8) return false;
    std::wstring s(buf, n);
    if (s.rfind(L"\\\\?\\", 0) == 0) s.erase(0, 4);
    if (!isDrivePath(s)) return false;  // UNC\server\share になった
    out = s;
    return true;
}

// path が folder そのものか、その下。名前の区切りごとに、大文字小文字を区別せずに比べる
inline bool isInside(const std::wstring& path, std::wstring folder) {
    while (!folder.empty() && folder.back() == L'\\') folder.pop_back();
    if (folder.empty() || path.size() < folder.size()) return false;
    const int n = static_cast<int>(folder.size());
    if (CompareStringOrdinal(path.c_str(), n, folder.c_str(), n, TRUE) != CSTR_EQUAL) return false;
    return path.size() == folder.size() || path[folder.size()] == L'\\';
}

// バンドルは丸ごとコピーして読むので、中にリンクがあれば断る (外の DLL が混ざる)
inline bool hasLinks(const std::wstring& dir, int depth = 0) {
    if (depth > 16) return true;
    WIN32_FIND_DATAW d{};
    const HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &d);
    if (h == INVALID_HANDLE_VALUE) return true;
    bool found = false;
    do {
        const std::wstring name = d.cFileName;
        if (name == L"." || name == L"..") continue;
        if ((d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(d.dwReserved0)) found = true;
        else if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) found = hasLinks(dir + L"\\" + name, depth + 1);
    } while (!found && FindNextFileW(h, &d));
    CloseHandle(h);
    return found;
}

inline std::wstring knownFolder(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::wstring s;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DONT_VERIFY, nullptr, &p)) && p) s = p;
    CoTaskMemFree(p);
    return s;
}

// コマンドラインの --allow <folder> (何度でも)
inline std::vector<std::wstring> allowArgs(const wchar_t* commandLine) {
    std::vector<std::wstring> out;
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(commandLine, &argc);
    if (!argv) return out;
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::wstring_view(argv[i]) == L"--allow") out.emplace_back(argv[++i]);
    }
    LocalFree(argv);
    return out;
}

class PathGuard {
public:
    explicit PathGuard(const std::vector<std::wstring>& allow = {}, std::wstring cwd = currentDir()) : cwd_(std::move(cwd)) {
        std::wstring dir, windows, exe;
        wchar_t buf[MAX_PATH]{};
        if (GetWindowsDirectoryW(buf, MAX_PATH)) resolveFolder(buf, windows);
        const DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
        if (n > 0 && n < MAX_PATH) {
            const std::wstring self(buf, n);
            resolveFolder(self.substr(0, self.find_last_of(L'\\')), exe);
        }
        // ドライブの直下、Windows の中、この exe のフォルダーで起動されたときは、カレントディレクトリを許さない
        if (resolveFolder(cwd_, dir) && dir.size() > 3 && !isInside(dir, windows) && !(isInside(dir, exe) && isInside(exe, dir))) {
            folders_.push_back(dir);
            writable_.push_back(dir);
        }
        for (const GUID* id : {&FOLDERID_ProgramFilesCommon, &FOLDERID_UserProgramFilesCommon}) {
            const std::wstring base = knownFolder(*id);
            if (!base.empty() && resolveFolder(base + L"\\VST3", dir)) folders_.push_back(dir);
        }
        for (const auto& a : allow) {
            if (resolveFolder(a, dir)) {
                folders_.push_back(dir);
                writable_.push_back(dir);
            } else {
                rejected_.push_back(a);
            }
        }
    }

    const std::vector<std::wstring>& folders() const { return folders_; }
    const std::vector<std::wstring>& rejected() const { return rejected_; }  // 使えなかった --allow

    // 文字列とリンクの検査だけ (場所は限らない)。ネットワークとデバイスは断る
    bool file(const std::string& path, std::wstring& out, std::string& err) const {
        return toDrivePath(widen(path), cwd_, out, err) && followLinks(out, err);
    }

    // 読む WAV。読み込むプラグインと同じフォルダーの中だけ
    bool wavInput(const std::string& path, std::wstring& out, std::string& err) const {
        if (!local(path, out, err)) return false;
        return isInsideAny(out, folders_) || refuse("WAV files can be read only from", folders_, err);
    }

    // 書く WAV。起動したフォルダーと --allow の中の、.wav の名前だけ。途中にリンクがあれば断る
    // (許したフォルダーそのものか、その上にあるリンクは、利用者が選んだ場所なので通す)
    bool wavOutput(const std::string& path, std::wstring& out, std::string& err) const {
        std::wstring given;
        if (!local(path, out, err) || !toDrivePath(widen(path), cwd_, given, err)) return false;
        const size_t slash = given.find_last_of(L'\\');
        const std::wstring name = given.substr(slash + 1);
        if (name.size() <= 4 || _wcsicmp(name.c_str() + name.size() - 4, L".wav") != 0) {
            err = "The output file name must end with .wav";
            return false;
        }
        if (writesThroughLink(given)) {
            err = "The output path goes through a link or junction, so it is not written";
            return false;
        }
        std::wstring parent = given.substr(0, slash < 3 ? 3 : slash), full;
        if (!followLinks(parent, err)) return false;
        if (!finalPath(parent, full)) {
            err = "The output folder does not exist";
            return false;
        }
        if (full.back() == L'\\') full.pop_back();
        out = full + L"\\" + name;
        return isInsideAny(out, writable_) || refuse("WAV files can be written only to", writable_, err);
    }

    // 作ったファイルが、本当に書いてよい場所にあるか (調べた後でフォルダーがすり替えられることがある)
    bool writtenInside(HANDLE h) const {
        wchar_t buf[MAX_PATH + 8]{};
        const DWORD n = GetFinalPathNameByHandleW(h, buf, MAX_PATH + 8, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (n == 0 || n >= MAX_PATH + 8) return false;
        std::wstring s(buf, n);
        if (s.rfind(L"\\\\?\\", 0) == 0) s.erase(0, 4);
        return isDrivePath(s) && isInsideAny(s, writable_);
    }

    // 読み込むプラグイン。out は調べた後のパスで、これを読み込む
    bool plugin(const std::string& path, std::wstring& out, std::string& err) const {
        if (!local(path, out, err)) return false;
        if (!isInsideAny(out, folders_)) return refuse("Plugins can be loaded only from", folders_, err);
        // .vst3 のフォルダーの中なら、読み込まれるのはバンドル全体 (vst3_processor.h の Module::open)
        const std::wstring root = dsp_scope::vst3::bundleRootOf(out).wstring();
        if (!root.empty()) {
            if (!isInsideAny(root, folders_)) return refuse("Plugins can be loaded only from", folders_, err);
            if (hasLinks(root)) {
                err = "The VST3 bundle contains a link or junction, or could not be read, so it is not loaded";
                return false;
            }
        }
        return true;
    }

private:
    // リンクを置き換え、ネットワークのドライブを断り、あるものは実際の長い名前にする
    bool local(const std::string& path, std::wstring& out, std::string& err) const {
        if (!file(path, out, err)) return false;
        if (isRemoteDrive(out)) {
            err = kNetworkError;
            return false;
        }
        std::wstring full;
        if (finalPath(out, full)) out = full;
        else if (GetFileAttributesW(out.c_str()) != INVALID_FILE_ATTRIBUTES) {
            err = "Could not check the path";
            return false;
        }
        return true;
    }
    // given (local で行き先がネットワークでないと確かめた後) の途中か最後に、許したフォルダーより下へ向くリンクがあるか
    bool writesThroughLink(const std::wstring& given) const {
        for (size_t end = 3; end < given.size();) {
            size_t next = given.find(L'\\', end);
            if (next == std::wstring::npos) next = given.size();
            std::wstring part = given.substr(0, next);
            end = next + 1;
            WIN32_FIND_DATAW d{};
            const HANDLE h = FindFirstFileW(part.c_str(), &d);
            if (h == INVALID_HANDLE_VALUE) return false;  // ここから先はまだない
            FindClose(h);
            if (!(d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || !IsReparseTagNameSurrogate(d.dwReserved0)) continue;
            std::wstring to;
            std::string err;
            if (!followLinks(part, err) || !finalPath(part, to)) return true;
            bool above = false;
            for (const auto& f : writable_) above = above || isInside(f, to);
            if (!above) return true;
        }
        return false;
    }
    bool resolveFolder(const std::wstring& in, std::wstring& out) const {
        std::string err;
        std::wstring p;
        if (!toDrivePath(in, cwd_, p, err) || !followLinks(p, err) || isRemoteDrive(p)) return false;
        if (!finalPath(p, out)) out = p;  // まだないフォルダー
        return true;
    }
    static bool isInsideAny(const std::wstring& p, const std::vector<std::wstring>& folders) {
        for (const auto& f : folders) {
            if (isInside(p, f)) return true;
        }
        return false;
    }
    static bool refuse(const char* what, const std::vector<std::wstring>& folders, std::string& err) {
        std::string list;
        for (const auto& f : folders) list += (list.empty() ? "" : ", ") + dsp_scope::detail::wideToUtf8(f);
        err = std::string(what) + " these folders: " + (list.empty() ? std::string("(none)") : list) +
              ". To use another folder, add --allow <folder> to the server's command line";
        return false;
    }

    std::wstring cwd_;
    std::vector<std::wstring> folders_, writable_, rejected_;  // writable_ は folders_ から標準の VST3 フォルダーを除いたもの
};

}  // namespace scope::guard
