#include "mcp/ide_lock.h"

#include <windows.h>
#include <bcrypt.h>
#include <sddl.h>

#include <array>
#include <cstdio>
#include <system_error>
#include <vector>

#include "core/json.h"
#include "core/text.h"

namespace mcp {

namespace {

std::wstring getEnvWide(const wchar_t* name) {
    DWORD len = ::GetEnvironmentVariableW(name, nullptr, 0);
    if (len == 0) return {};
    std::wstring val(len, L'\0');
    DWORD got = ::GetEnvironmentVariableW(name, val.data(), len);
    if (got == 0 || got >= len) return {};
    val.resize(got);
    return val;
}

PSECURITY_DESCRIPTOR createCurrentUserSd() {
    HANDLE token = nullptr;
    if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token)) return nullptr;
    DWORD needed = 0;
    ::GetTokenInformation(token, TokenUser, nullptr, 0, &needed);
    if (needed == 0) {
        ::CloseHandle(token);
        return nullptr;
    }
    std::vector<BYTE> buf(needed);
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (::GetTokenInformation(token, TokenUser, buf.data(), needed, &needed)) {
        auto* user = reinterpret_cast<TOKEN_USER*>(buf.data());
        LPWSTR sidStr = nullptr;
        if (::ConvertSidToStringSidW(user->User.Sid, &sidStr)) {
            std::wstring sddl = L"D:P(A;;GA;;;";
            sddl += sidStr;
            sddl += L")";
            ::LocalFree(sidStr);
            ::ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr);
        }
    }
    ::CloseHandle(token);
    return sd;
}

bool writePrivateFileAtomic(const std::filesystem::path& target, std::string_view bytes, std::string* error) {
    std::error_code ec;
    std::filesystem::create_directories(target.parent_path(), ec);
    if (ec) {
        if (error) *error = "create_directories failed: " + ec.message();
        return false;
    }

    const std::filesystem::path tmp = target.wstring() + L".tmp." + std::to_wstring(::GetCurrentProcessId());
    PSECURITY_DESCRIPTOR sd = createCurrentUserSd();
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = sd;
    sa.bInheritHandle = FALSE;

    HANDLE h = ::CreateFileW(
        tmp.c_str(),
        GENERIC_WRITE,
        0,
        sd ? &sa : nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (sd) ::LocalFree(sd);

    if (h == INVALID_HANDLE_VALUE) {
        if (error) *error = "CreateFileW failed: " + std::to_string(::GetLastError());
        return false;
    }

    size_t offset = 0;
    bool writeOk = true;
    while (offset < bytes.size()) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(bytes.size() - offset, 1u << 20));
        DWORD written = 0;
        if (!::WriteFile(h, bytes.data() + offset, chunk, &written, nullptr) || written == 0) {
            writeOk = false;
            if (error) *error = "WriteFile failed: " + std::to_string(::GetLastError());
            break;
        }
        offset += written;
    }
    ::CloseHandle(h);

    if (!writeOk) {
        ::DeleteFileW(tmp.c_str());
        return false;
    }

    if (!::MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        if (error) *error = "MoveFileExW failed: " + std::to_string(::GetLastError());
        ::DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

}  // namespace

std::string generateAuthToken() {
    std::array<uint8_t, 16> bytes{};
    ::BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    // UUID v4 のバージョンとバリアントビットを設定
    bytes[6] = static_cast<uint8_t>((bytes[6] & 0x0Fu) | 0x40u);
    bytes[8] = static_cast<uint8_t>((bytes[8] & 0x3Fu) | 0x80u);

    char buf[37];
    std::snprintf(
        buf, sizeof(buf),
        "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
        bytes[0], bytes[1], bytes[2], bytes[3],
        bytes[4], bytes[5],
        bytes[6], bytes[7],
        bytes[8], bytes[9],
        bytes[10], bytes[11], bytes[12], bytes[13], bytes[14], bytes[15]);
    return std::string(buf);
}

std::filesystem::path ideLockDirectory() {
    const std::wstring configDir = getEnvWide(L"CLAUDE_CONFIG_DIR");
    if (!configDir.empty()) {
        return std::filesystem::path(configDir) / L"ide";
    }
    const std::wstring userProfile = getEnvWide(L"USERPROFILE");
    if (!userProfile.empty()) {
        return std::filesystem::path(userProfile) / L".claude" / L"ide";
    }
    return {};
}

IdeLockFile::~IdeLockFile() { remove(); }

bool IdeLockFile::create(uint16_t port, const std::vector<std::filesystem::path>& workspaceFolders,
                         std::string authToken, std::string* error) {
    remove();
    const std::filesystem::path dir = ideLockDirectory();
    if (dir.empty()) {
        if (error) *error = "Could not determine Claude IDE lock directory";
        return false;
    }

    port_ = port;
    authToken_ = std::move(authToken);
    path_ = dir / (std::to_wstring(port) + L".lock");
    if (!writeLocked(workspaceFolders, error)) {
        path_.clear();
        authToken_.clear();
        port_ = 0;
        return false;
    }
    return true;
}

bool IdeLockFile::updateFolders(const std::vector<std::filesystem::path>& workspaceFolders,
                                std::string* error) {
    if (path_.empty()) {
        if (error) *error = "Lock file is not created";
        return false;
    }
    return writeLocked(workspaceFolders, error);
}

void IdeLockFile::remove() {
    if (!path_.empty()) {
        std::error_code ec;
        std::filesystem::remove(path_, ec);
        path_.clear();
    }
    authToken_.clear();
    port_ = 0;
}

bool IdeLockFile::writeLocked(const std::vector<std::filesystem::path>& workspaceFolders, std::string* error) {
    json::Value foldersArr = json::Value::makeArray();
    for (const auto& f : workspaceFolders) {
        foldersArr.push(core::pathUtf8(f));
    }

    json::Value doc = json::Value::makeObject()
                          .set("pid", static_cast<int64_t>(::GetCurrentProcessId()))
                          .set("workspaceFolders", std::move(foldersArr))
                          .set("ideName", "PrestoIDE")
                          .set("transport", "ws")
                          .set("runningInWindows", true)
                          .set("authToken", authToken_);

    const std::string content = json::dump(doc);
    return writePrivateFileAtomic(path_, content, error);
}

}  // namespace mcp
