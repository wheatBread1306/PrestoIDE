#include "app/ai_logic.h"

#include <windows.h>

#include <winioctl.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>

#include "core/text.h"

namespace app {

namespace fs = std::filesystem;

namespace {

std::string toLowerAscii(std::string_view s) {
    std::string out(s);
    for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return out;
}

bool isBatchFile(const fs::path& p) {
    const std::string ext = toLowerAscii(core::toUtf8(p.extension().wstring()));
    return ext == ".cmd" || ext == ".bat";
}

fs::path defaultCmdExe() {
    wchar_t buf[MAX_PATH]{};
    const DWORD n = GetEnvironmentVariableW(L"ComSpec", buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) return fs::path(buf);
    wchar_t sys[MAX_PATH]{};
    const UINT sn = GetSystemDirectoryW(sys, MAX_PATH);
    if (sn > 0 && sn < MAX_PATH) return fs::path(sys) / L"cmd.exe";
    return fs::path(L"C:\\Windows\\System32\\cmd.exe");
}

std::string formatDisplayCommand(std::string_view toolName, const std::vector<std::wstring>& args) {
    std::string out(toolName);
    for (const auto& a : args) {
        out.push_back(' ');
        out += core::toUtf8(core::quoteArg(a));
    }
    return out;
}

bool isSep(wchar_t c) { return c == L'\\' || c == L'/'; }

bool isDriveRoot(const std::wstring& p) {
    return p.size() >= 2 && p[1] == L':' && ((p[0] >= L'A' && p[0] <= L'Z') || (p[0] >= L'a' && p[0] <= L'z'));
}

// "C:\"、"\\server\share\"、"\\?\Volume{...}\" の長さ。どれでもなければ 0
size_t rootLength(const std::wstring& p) {
    if (p.starts_with(LR"(\\?\Volume{)")) {
        const size_t slash = p.find(L'\\', 4);
        return slash == std::wstring::npos ? p.size() : slash + 1;
    }
    if (p.size() > 2 && p[0] == L'\\' && p[1] == L'\\') {
        if (p[2] == L'?' || p[2] == L'.') return 0;
        const size_t share = p.find(L'\\', 2);
        if (share == std::wstring::npos) return p.size();
        const size_t end = p.find(L'\\', share + 1);
        return end == std::wstring::npos ? p.size() : end + 1;
    }
    if (isDriveRoot(p) && (p.size() == 2 || p[2] == L'\\')) return std::min<size_t>(3, p.size());
    return 0;
}

// \\?\C:\ と \\?\UNC\ の書き方を普通の形にする
std::wstring plainForm(std::wstring p) {
    std::ranges::replace(p, L'/', L'\\');
    if (p.starts_with(LR"(\\?\UNC\)")) return LR"(\\)" + p.substr(8);
    if (p.starts_with(LR"(\\?\)") && isDriveRoot(p.substr(4))) return p.substr(4);
    return p;
}

// "." と ".." を文字列だけで畳む (名前は変えない)
std::wstring collapseDots(const std::wstring& path) {
    const size_t root = rootLength(path);
    std::vector<std::wstring_view> parts;
    for (size_t i = root; i < path.size();) {
        size_t next = path.find(L'\\', i);
        if (next == std::wstring::npos) next = path.size();
        const std::wstring_view part(path.data() + i, next - i);
        if (part == L"..") {
            if (!parts.empty()) parts.pop_back();
        } else if (!part.empty() && part != L".") {
            parts.push_back(part);
        }
        i = next + 1;
    }
    std::wstring out = path.substr(0, root);
    for (const auto part : parts) {
        if (!out.empty() && out.back() != L'\\') out.push_back(L'\\');
        out += part;
    }
    return out;
}

// リンクの行き先をパスにする。ファイルでもフォルダーでもないもの (パイプやデバイス) は空
std::wstring linkDestination(std::wstring name, bool relative, const std::wstring& parent) {
    std::ranges::replace(name, L'/', L'\\');
    if (name.empty() || name.find(L'\0') != std::wstring::npos) return {};
    if (relative) {
        if (name.size() >= 2 && name[0] == L'\\' && name[1] == L'\\') return {};
        const size_t root = rootLength(parent);
        const std::wstring base = name[0] == L'\\' ? parent.substr(0, root) : parent + L"\\";
        return collapseDots(base + (name[0] == L'\\' ? name.substr(1) : name));
    }
    if (!name.starts_with(LR"(\??\)")) return {};
    const std::wstring rest = name.substr(4);
    if (rest.starts_with(L"UNC\\")) return collapseDots(LR"(\\)" + rest.substr(4));
    if (rest.starts_with(L"Volume{")) return collapseDots(LR"(\\?\)" + rest);
    if (isDriveRoot(rest) && (rest.size() == 2 || rest[2] == L'\\')) {
        return collapseDots(rest.size() == 2 ? rest + L"\\" : rest);
    }
    return {};
}

std::wstring extendedForm(const std::wstring& p) {
    if (p.starts_with(LR"(\\?\)")) return p;
    if (p.starts_with(LR"(\\)")) return LR"(\\?\UNC\)" + p.substr(2);
    return LR"(\\?\)" + p;
}

PathProbe readPathElement(const std::wstring& path) {
    using Kind = PathProbe::Kind;
    const auto failed = [] {
        switch (GetLastError()) {
            case ERROR_FILE_NOT_FOUND:
            case ERROR_PATH_NOT_FOUND:
            case ERROR_INVALID_NAME:
            case ERROR_INVALID_DRIVE:
            case ERROR_NOT_READY:
            case ERROR_BAD_NETPATH:
            case ERROR_BAD_NET_NAME: return PathProbe{Kind::Missing};
            default: return PathProbe{Kind::Unknown};
        }
    };
    const std::wstring full = extendedForm(path);
    const DWORD attr = GetFileAttributesW(full.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) return failed();
    if (!(attr & FILE_ATTRIBUTE_REPARSE_POINT)) return {Kind::Plain};
    WIN32_FIND_DATAW data{};
    const HANDLE find = FindFirstFileW(full.c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) return {Kind::Unknown};
    FindClose(find);
    // OneDrive などの、別の場所を指さないものは開かない
    const DWORD tag = data.dwReserved0;
    if (!IsReparseTagNameSurrogate(tag)) return {Kind::Plain};
    if (tag != IO_REPARSE_TAG_SYMLINK && tag != IO_REPARSE_TAG_MOUNT_POINT) return {Kind::Unknown};

    const HANDLE h = CreateFileW(full.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                 OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {Kind::Unknown};
    std::vector<unsigned char> b(MAXIMUM_REPARSE_DATA_BUFFER_SIZE);
    DWORD got = 0;
    const BOOL ok = DeviceIoControl(h, FSCTL_GET_REPARSE_POINT, nullptr, 0, b.data(), static_cast<DWORD>(b.size()),
                                    &got, nullptr);
    CloseHandle(h);
    // REPARSE_DATA_BUFFER: tag(4) len(2) 予備(2) 置き換え名の位置(2) 長さ(2) 表示名の位置(2) 長さ(2) [flags(4)] 名前
    const bool symlink = tag == IO_REPARSE_TAG_SYMLINK;
    const size_t header = symlink ? 20u : 16u;
    if (!ok || got < header) return {Kind::Unknown};
    USHORT offset = 0, length = 0;
    std::memcpy(&offset, b.data() + 8, 2);
    std::memcpy(&length, b.data() + 10, 2);
    ULONG flags = 0;
    if (symlink) std::memcpy(&flags, b.data() + 16, 4);
    if (header + offset + length > got) return {Kind::Unknown};
    PathProbe r{Kind::Link};
    r.target.resize(length / 2);
    std::memcpy(r.target.data(), b.data() + header + offset, r.target.size() * 2);
    r.relative = (flags & 1) != 0;
    return r;
}

std::wstring queryDosDrive(const std::wstring& drive) {
    wchar_t buf[2048]{};
    return QueryDosDeviceW(drive.c_str(), buf, 2048) ? std::wstring(buf) : std::wstring();
}

// AI が指定してよい名前か。末尾の空白とピリオドは開く側で消えて別の名前になり、':' は別のストリームを指す
bool hasAmbiguousName(const std::wstring& full) {
    const std::wstring p = plainForm(full);
    for (size_t i = rootLength(p); i < p.size();) {
        size_t next = p.find(L'\\', i);
        if (next == std::wstring::npos) next = p.size();
        if (next > i && (p[next - 1] == L' ' || p[next - 1] == L'.')) return true;
        if (p.find(L':', i) < next) return true;
        i = next + 1;
    }
    return false;
}

std::wstring fullPathName(const std::wstring& p) {
    const DWORD need = GetFullPathNameW(p.c_str(), 0, nullptr, nullptr);
    if (need == 0) return {};
    std::wstring out(need, L'\0');
    const DWORD got = GetFullPathNameW(p.c_str(), need, out.data(), nullptr);
    if (got == 0 || got >= need) return {};
    out.resize(got);
    return out;
}

}  // namespace

const LinkProbe& systemLinkProbe() {
    static const LinkProbe probe{readPathElement, queryDosDrive};
    return probe;
}

bool linksStayInside(const fs::path& full, const std::vector<fs::path>& folders, const LinkProbe& probe) {
    constexpr int kMaxHops = 63;  // Windows がたどる上限
    std::wstring path = plainForm(full.wstring());
    for (int hop = 0; hop <= kMaxHops; ++hop) {
        const size_t root = rootLength(path);
        if (root == 0 || path.size() > 32767) return false;
        const bool network = isSep(path[0]) && !path.starts_with(LR"(\\?\Volume{)");
        // 途中で行き先がネットワークに変わっても、ワークスペースの中 (共有を開いているとき) だけは進む
        if (network && !isInsideFolders(path, folders)) return false;
        if (isDriveRoot(path)) {
            // subst のドライブは行き先に置き換える (行き先が UNC のこともある)
            const std::wstring device = probe.dosDevice(path.substr(0, 2));
            if (device.starts_with(LR"(\??\)")) {
                std::wstring to = linkDestination(device, false, {});
                if (to.empty()) return false;
                if (!to.starts_with(LR"(\\?\Volume{)")) {
                    if (path.size() > 3) {
                        if (to.back() != L'\\') to.push_back(L'\\');
                        to += path.substr(3);
                    }
                    path = std::move(to);
                    continue;
                }
            }
        }
        bool replaced = false;
        for (size_t at = root; at < path.size() && !replaced;) {
            size_t next = path.find(L'\\', at);
            if (next == std::wstring::npos) next = path.size();
            if (next == at) {
                at = next + 1;
                continue;
            }
            const std::wstring part = path.substr(0, next);
            const PathProbe r = probe.read(part);
            if (r.kind == PathProbe::Kind::Missing) return true;  // この先はまだ無い
            if (r.kind == PathProbe::Kind::Unknown) return false;
            if (r.kind == PathProbe::Kind::Link) {
                const size_t parentEnd = std::max(at - 1, root);
                std::wstring to = linkDestination(r.target, r.relative, path.substr(0, parentEnd));
                if (to.empty()) return false;
                if (next < path.size()) {
                    if (to.back() != L'\\') to.push_back(L'\\');
                    to += path.substr(next + 1);
                }
                path = std::move(to);
                replaced = true;
            }
            at = next + 1;
        }
        if (!replaced) return true;
    }
    return false;  // 輪になっている
}

int byteColToUtf16(std::string_view line, int byteCol) {
    if (byteCol <= 0) return 0;
    const size_t limit = std::min(static_cast<size_t>(byteCol), line.size());
    int utf16 = 0;
    size_t i = 0;
    while (i < limit) {
        const auto b = static_cast<unsigned char>(line[i]);
        if (b < 0x80) {
            i += 1;
            utf16 += 1;
        } else if ((b & 0xE0) == 0xC0) {
            i += 2;
            utf16 += 1;
        } else if ((b & 0xF0) == 0xE0) {
            i += 3;
            utf16 += 1;
        } else if ((b & 0xF8) == 0xF0) {
            i += 4;
            utf16 += 2;  // サロゲートペア
        } else {
            // 不正バイトや途中バイトは 1 バイト進める
            i += 1;
            utf16 += 1;
        }
    }
    return utf16;
}

int utf16ColToByte(std::string_view line, int utf16Col) {
    if (utf16Col <= 0) return 0;
    int utf16 = 0;
    size_t i = 0;
    while (i < line.size() && utf16 < utf16Col) {
        const auto b = static_cast<unsigned char>(line[i]);
        size_t step = 1;
        int units = 1;
        if (b < 0x80) {
            step = 1;
            units = 1;
        } else if ((b & 0xE0) == 0xC0) {
            step = 2;
            units = 1;
        } else if ((b & 0xF0) == 0xE0) {
            step = 3;
            units = 1;
        } else if ((b & 0xF8) == 0xF0) {
            step = 4;
            units = 2;
        }
        if (utf16 + units > utf16Col) break;
        i = std::min(i + step, line.size());
        utf16 += units;
    }
    return static_cast<int>(i);
}

std::string languageIdForPath(const fs::path& path) {
    const std::string name = toLowerAscii(core::toUtf8(path.filename().wstring()));
    if (name == "cmakelists.txt") return "cmake";
    const std::string ext = toLowerAscii(core::toUtf8(path.extension().wstring()));
    if (ext == ".cpp" || ext == ".cc" || ext == ".cxx" || ext == ".hpp" || ext == ".hh" || ext == ".hxx" ||
        ext == ".h" || ext == ".inl" || ext == ".ipp" || ext == ".ixx") {
        return "cpp";
    }
    if (ext == ".c") return "c";
    if (ext == ".cmake") return "cmake";
    if (ext == ".json" || ext == ".jsonc") return "json";
    if (ext == ".md" || ext == ".markdown") return "markdown";
    if (ext == ".py") return "python";
    if (ext == ".js" || ext == ".mjs" || ext == ".cjs") return "javascript";
    if (ext == ".ts" || ext == ".mts" || ext == ".cts") return "typescript";
    if (ext == ".html" || ext == ".htm") return "html";
    if (ext == ".css") return "css";
    if (ext == ".ps1") return "powershell";
    if (ext == ".sh" || ext == ".bash") return "shellscript";
    if (ext == ".bat" || ext == ".cmd") return "bat";
    if (ext == ".xml" || ext == ".svg") return "xml";
    if (ext == ".yml" || ext == ".yaml") return "yaml";
    if (ext == ".toml") return "toml";
    return "plaintext";
}

bool isNetworkOrDevicePath(std::wstring_view path) {
    const auto sep = [](wchar_t c) { return c == L'\\' || c == L'/'; };
    if (path.size() >= 2 && sep(path[0]) && sep(path[1])) return true;
    return path.size() >= 4 && sep(path[0]) && path[1] == L'?' && path[2] == L'?' && sep(path[3]);
}

bool isInsideFolders(const fs::path& file, const std::vector<fs::path>& folders) {
    const std::wstring key = core::pathKey(file);
    for (const fs::path& folder : folders) {
        std::wstring base = core::pathKey(folder);
        if (base.empty()) continue;
        if (key == base) return true;
        if (base.back() != L'\\') base.push_back(L'\\');  // C:\a は C:\ab を含まない
        if (key.starts_with(base)) return true;
    }
    return false;
}

std::optional<fs::path> resolveToolPath(std::string_view raw, const fs::path& root,
                                        const std::vector<fs::path>& folders, bool fromAi,
                                        const std::function<fs::path(const fs::path&)>& canonicalize,
                                        const LinkProbe& probe) {
    if (raw.empty()) return fs::path();
    fs::path p = core::pathFromUtf8(raw);
    if (p.is_relative() && !root.empty()) {
        p = root / p;
    }
    if (!fromAi) return canonicalize(p);

    // 途中の NUL より後は Windows が捨てるので、調べた文字列と開くファイルがずれる
    if (raw.find('\0') != std::string_view::npos) return std::nullopt;
    const auto outsideNetwork = [&](const fs::path& x) {
        return isNetworkOrDevicePath(x.native()) && !isInsideFolders(x, folders);
    };
    // ".." を先に畳み、調べたものと同じ文字列をファイルシステムに渡す
    const fs::path normal = p.lexically_normal();
    if ((isNetworkOrDevicePath(p.native()) || isNetworkOrDevicePath(normal.native())) &&
        !isInsideFolders(normal, folders)) {
        return std::nullopt;
    }
    // 開くときに Windows が使うのと同じ形にして調べる。NUL や CON はデバイスになる
    const fs::path full = fullPathName(normal.native());
    if (full.empty() || outsideNetwork(full) || hasAmbiguousName(full.native())) return std::nullopt;
    if (!linksStayInside(full, folders, probe)) return std::nullopt;
    fs::path result = canonicalize(full);
    if (outsideNetwork(result)) return std::nullopt;
    return result;
}

json::Value makeSelectionChangedParams(const fs::path& filePath, std::string_view text, int startLine, int startChar,
                                       int endLine, int endChar, bool isEmpty) {
    auto start = json::Value::makeObject().set("line", startLine).set("character", startChar);
    auto end = json::Value::makeObject().set("line", endLine).set("character", endChar);
    auto sel = json::Value::makeObject()
                   .set("start", std::move(start))
                   .set("end", std::move(end))
                   .set("isEmpty", isEmpty);
    return json::Value::makeObject()
        .set("text", std::string(text))
        .set("filePath", core::pathUtf8(filePath))
        .set("fileUrl", core::pathToUri(filePath))
        .set("selection", std::move(sel));
}

json::Value makeAtMentionedParams(const fs::path& filePath, std::optional<int> lineStart, std::optional<int> lineEnd) {
    auto obj = json::Value::makeObject().set("filePath", core::pathUtf8(filePath));
    if (lineStart && lineEnd) {
        obj.set("lineStart", *lineStart).set("lineEnd", *lineEnd);
    }
    return obj;
}

std::vector<DetectedAiTool> detectAiTools(const core::Environment& env) {
    struct Def {
        const char* id;
        const char* displayName;
        const wchar_t* exeName;
        const wchar_t* cmdName;
    };
    static constexpr Def kDefs[] = {
        {"claude", "Claude Code", L"claude.exe", L"claude.cmd"},
        {"codex", "Codex CLI", L"codex.exe", L"codex.cmd"},
        {"agy", "Antigravity CLI", L"agy.exe", L"agy.cmd"},
    };
    std::vector<DetectedAiTool> found;
    for (const auto& d : kDefs) {
        fs::path p = core::findOnPath(env, d.exeName);
        if (p.empty()) p = core::findOnPath(env, d.cmdName);
        if (!p.empty()) {
            found.push_back({d.id, d.displayName, std::move(p)});
        }
    }
    return found;
}

std::optional<AiRegisterCommand> buildAiRegisterCommand(std::string_view toolId, const fs::path& toolPath,
                                                        const fs::path& prestoExe, const fs::path& cmdExe) {
    AiRegisterCommand cmd;
    cmd.toolId = std::string(toolId);
    cmd.toolDir = toolPath.parent_path();
    const std::wstring exeW = prestoExe.wstring();
    std::vector<std::wstring> innerArgs;

    if (toolId == "claude") {
        cmd.displayName = "Claude Code";
        innerArgs = {L"mcp", L"add", L"--scope", L"user", L"presto-ide", L"--", exeW, L"--mcp"};
    } else if (toolId == "codex") {
        cmd.displayName = "Codex CLI";
        innerArgs = {L"mcp", L"add", L"presto-ide", L"--", exeW, L"--mcp"};
    } else if (toolId == "agy") {
        cmd.displayName = "Antigravity CLI";
        innerArgs = {L"mcp", L"add", L"presto-ide", L"--", exeW, L"--mcp"};
    } else {
        return std::nullopt;
    }

    cmd.displayCommand = formatDisplayCommand(toolId, innerArgs);
    if (isBatchFile(toolPath)) {
        cmd.exe = cmdExe.empty() ? defaultCmdExe() : cmdExe;
        // cmd /c " "<tool.cmd>" args... " の形にしてパス中の空白も安全に扱う
        cmd.rawArgs = L"/e:ON /v:OFF /d /s /c \"" + core::buildCommandLine(toolPath, innerArgs) + L"\"";
    } else {
        cmd.exe = toolPath;
        cmd.args = std::move(innerArgs);
    }
    return cmd;
}

bool isAlreadyRegisteredOutput(std::string_view output) {
    const std::string lower = toLowerAscii(output);
    return lower.find("already exists") != std::string::npos ||
           lower.find("already registered") != std::string::npos ||
           lower.find("already configured") != std::string::npos ||
           lower.find("duplicate") != std::string::npos;
}

}  // namespace app
