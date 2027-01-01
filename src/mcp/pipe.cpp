#include "mcp/pipe.h"

#include <aclapi.h>
#include <sddl.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <map>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "core/text.h"

namespace mcp {

namespace {

constexpr DWORD kPipeBufSize = 64u * 1024u;

uint64_t fnv1a64(std::string_view bytes) {
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : bytes) {
        h ^= static_cast<uint64_t>(c);
        h *= 1099511628211ULL;
    }
    return h;
}

// 現在のユーザーだけがフルアクセスできる SECURITY_DESCRIPTOR を作る (呼び出し側が LocalFree で解放)
PSECURITY_DESCRIPTOR createCurrentUserSecurityDescriptor() {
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
            std::wstring sddl = L"D:(A;;GA;;;";
            sddl += sidStr;
            sddl += L")";
            ::LocalFree(sidStr);
            ::ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr);
        }
    }
    ::CloseHandle(token);
    return sd;
}

// 現在のユーザーの SID か BUILTIN\Administrators か
bool isOwnSid(PSID owner) {
    if (::IsWellKnownSid(owner, WinBuiltinAdministratorsSid)) return true;
    HANDLE token = nullptr;
    if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    alignas(TOKEN_USER) BYTE buf[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    DWORD got = 0;
    const bool ok = ::GetTokenInformation(token, TokenUser, buf, sizeof(buf), &got) &&
                    ::EqualSid(owner, reinterpret_cast<TOKEN_USER*>(buf)->User.Sid);
    ::CloseHandle(token);
    return ok;
}

// ラベルが無いオブジェクトは中整合性の扱い
bool isMediumOrHigher(PACL sacl) {
    if (!sacl) return true;
    for (DWORD i = 0; i < sacl->AceCount; ++i) {
        void* ace = nullptr;
        if (!::GetAce(sacl, i, &ace)) return false;
        if (static_cast<ACE_HEADER*>(ace)->AceType != SYSTEM_MANDATORY_LABEL_ACE_TYPE) continue;
        PSID sid = &static_cast<SYSTEM_MANDATORY_LABEL_ACE*>(ace)->SidStart;
        const DWORD last = static_cast<DWORD>(*::GetSidSubAuthorityCount(sid)) - 1;
        if (*::GetSidSubAuthority(sid, last) < SECURITY_MANDATORY_MEDIUM_RID) return false;
    }
    return true;
}

struct PipeConn {
    uint64_t id = 0;
    HANDLE pipe = INVALID_HANDLE_VALUE;
    HANDLE closeEvent = nullptr;
    std::mutex writeMutex;
    std::atomic<bool> closed{false};
    std::atomic<bool> finished{false};
    std::thread thread;

    ~PipeConn() {
        if (closeEvent) ::CloseHandle(closeEvent);
        if (pipe != INVALID_HANDLE_VALUE) ::CloseHandle(pipe);
    }

    void requestClose() {
        closed.store(true);
        if (closeEvent) ::SetEvent(closeEvent);
        if (pipe != INVALID_HANDLE_VALUE) ::CancelIoEx(pipe, nullptr);
    }

    bool writeLine(std::string_view line) {
        std::lock_guard lock(writeMutex);
        if (closed.load() || pipe == INVALID_HANDLE_VALUE) return false;

        std::string payload;
        payload.reserve(line.size() + 1);
        payload.append(line);
        payload.push_back('\n');

        HANDLE ev = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!ev) return false;

        size_t writtenTotal = 0;
        bool ok = true;
        while (writtenTotal < payload.size()) {
            OVERLAPPED ov{};
            ov.hEvent = ev;
            ::ResetEvent(ev);
            const DWORD chunk = static_cast<DWORD>(std::min<size_t>(payload.size() - writtenTotal, 1u << 20));
            DWORD written = 0;
            BOOL res = ::WriteFile(pipe, payload.data() + writtenTotal, chunk, &written, &ov);
            if (!res) {
                const DWORD err = ::GetLastError();
                if (err != ERROR_IO_PENDING) {
                    ok = false;
                    break;
                }
                HANDLE waits[2] = {ev, closeEvent};
                const DWORD wr = ::WaitForMultipleObjects(closeEvent ? 2u : 1u, waits, FALSE, INFINITE);
                if (wr != WAIT_OBJECT_0) {
                    ::CancelIoEx(pipe, &ov);
                    ok = false;
                    break;
                }
                if (!::GetOverlappedResult(pipe, &ov, &written, FALSE)) {
                    ok = false;
                    break;
                }
            }
            if (written == 0) {
                ok = false;
                break;
            }
            writtenTotal += written;
        }
        ::CloseHandle(ev);
        return ok;
    }
};

}  // namespace

std::string pipeNameForFolder(const std::filesystem::path& folder) {
    std::error_code ec;
    std::filesystem::path norm = std::filesystem::weakly_canonical(folder, ec);
    if (ec || norm.empty()) {
        ec.clear();
        norm = std::filesystem::absolute(folder, ec).lexically_normal();
    }

    std::wstring w = norm.wstring();
    for (wchar_t& ch : w) {
        if (ch == L'/') ch = L'\\';
    }
    while (!w.empty() && w.back() == L'\\') {
        w.pop_back();
    }
    if (!w.empty()) {
        ::CharLowerBuffW(w.data(), static_cast<DWORD>(w.size()));
    }

    const std::string utf8 = core::toUtf8(w);
    const uint64_t hash = fnv1a64(utf8);
    char hex[17];
    std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(hash));
    return std::string(R"(\\.\pipe\PrestoIDE-mcp-)") + hex;
}

bool isTrustedPipe(HANDLE pipe) {
    // INVALID_HANDLE_VALUE は自分のプロセスを指す疑似ハンドルと同じ値で、調べると通ってしまう
    if (pipe == INVALID_HANDLE_VALUE) return false;
    // サーバーのプロセス ID ではなくオブジェクトを調べる (ID の使い回しが無く、昇格の有無が違っても調べられる)
    PSID owner = nullptr;
    PACL sacl = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (::GetSecurityInfo(pipe, SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION | LABEL_SECURITY_INFORMATION, &owner,
                          nullptr, nullptr, &sacl, &sd) != ERROR_SUCCESS) {
        return false;
    }
    const bool ok = owner && isOwnSid(owner) && isMediumOrHigher(sacl);
    ::LocalFree(sd);
    return ok;
}

struct PipeServer::Impl {
    std::atomic<bool> running{false};
    std::atomic<bool> stopping{false};
    std::string pipeName;
    std::wstring pipeNameW;
    Callbacks cb;
    HANDLE stopEvent = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;

    std::mutex mutex;
    uint64_t nextConnId = 1;
    std::map<uint64_t, std::shared_ptr<PipeConn>> conns;
    std::vector<std::shared_ptr<PipeConn>> finishedConns;
    std::thread acceptThread;

    // 失敗したら INVALID_HANDLE_VALUE。理由は error に入れる
    HANDLE createInstance(std::string* error = nullptr) const {
        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.lpSecurityDescriptor = sd;
        sa.bInheritHandle = FALSE;
        const HANDLE h = ::CreateNamedPipeW(
            pipeNameW.c_str(),
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            PIPE_UNLIMITED_INSTANCES,
            kPipeBufSize,
            kPipeBufSize,
            0,
            sd ? &sa : nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            if (error) *error = "CreateNamedPipeW failed: " + std::to_string(::GetLastError());
            return h;
        }
        // 同じ名前が既にあると、黙ってその仲間になる。セキュリティ記述子は最初に作った側のものなので、
        // 自分のハンドルを調べれば他人のパイプと分かる。同じフォルダーの別ウィンドウとは名前を共有してよい
        if (!isTrustedPipe(h)) {
            ::CloseHandle(h);
            if (error) *error = "Pipe name is already taken by an untrusted process: " + pipeName;
            return INVALID_HANDLE_VALUE;
        }
        return h;
    }

    void joinFinished() {
        std::vector<std::shared_ptr<PipeConn>> toJoin;
        {
            std::lock_guard lock(mutex);
            for (auto it = conns.begin(); it != conns.end();) {
                if (it->second->finished.load()) {
                    toJoin.push_back(it->second);
                    it = conns.erase(it);
                } else {
                    ++it;
                }
            }
            for (auto& c : finishedConns) toJoin.push_back(std::move(c));
            finishedConns.clear();
        }
        for (auto& c : toJoin) {
            if (c->thread.joinable()) c->thread.join();
        }
    }

    void handleClient(std::shared_ptr<PipeConn> conn) {
        if (!stopping.load() && cb.onOpen) {
            cb.onOpen(conn->id);
        }

        HANDLE readEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
        std::string buf;
        char chunk[4096];

        if (readEvent) {
            while (!stopping.load() && !conn->closed.load()) {
                OVERLAPPED ov{};
                ov.hEvent = readEvent;
                ::ResetEvent(readEvent);
                DWORD bytesRead = 0;
                BOOL ok = ::ReadFile(conn->pipe, chunk, static_cast<DWORD>(sizeof(chunk)), &bytesRead, &ov);
                if (!ok) {
                    const DWORD err = ::GetLastError();
                    if (err == ERROR_IO_PENDING) {
                        HANDLE waits[3] = {readEvent, stopEvent, conn->closeEvent};
                        const DWORD wr = ::WaitForMultipleObjects(3, waits, FALSE, INFINITE);
                        if (wr != WAIT_OBJECT_0) {
                            ::CancelIoEx(conn->pipe, &ov);
                            break;
                        }
                        if (!::GetOverlappedResult(conn->pipe, &ov, &bytesRead, FALSE)) {
                            break;
                        }
                    } else {
                        break;
                    }
                }
                if (bytesRead == 0) break;

                // 改行は新しく届いた分だけを探す (先頭から探し直すと、長い 1 行で時間が大きさの 2 乗になる)
                size_t from = buf.size();
                buf.append(chunk, bytesRead);

                size_t nl = std::string::npos;
                while ((nl = buf.find('\n', from)) != std::string::npos) {
                    std::string line = buf.substr(0, nl);
                    buf.erase(0, nl + 1);
                    from = 0;
                    if (!line.empty() && line.back() == '\r') {
                        line.pop_back();
                    }
                    if (!line.empty() && !stopping.load() && cb.onMessage) {
                        cb.onMessage(conn->id, line);
                    }
                }
                if (buf.size() > kMaxLineBytes) {
                    break;
                }
            }
            ::CloseHandle(readEvent);
        }

        conn->closed.store(true);
        ::DisconnectNamedPipe(conn->pipe);
        if (!stopping.load() && cb.onClose) {
            cb.onClose(conn->id);
        }
        conn->finished.store(true);
    }

    void acceptLoop(HANDLE firstPipe) {
        HANDLE connectEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
        HANDLE current = firstPipe;

        while (!stopping.load()) {
            if (current == INVALID_HANDLE_VALUE) {
                current = createInstance();
                if (current == INVALID_HANDLE_VALUE) {
                    if (::WaitForSingleObject(stopEvent, 50) == WAIT_OBJECT_0) break;
                    continue;
                }
            }

            OVERLAPPED ov{};
            ov.hEvent = connectEvent;
            ::ResetEvent(connectEvent);

            bool connected = false;
            if (::ConnectNamedPipe(current, &ov)) {
                connected = true;
            } else {
                const DWORD err = ::GetLastError();
                if (err == ERROR_PIPE_CONNECTED) {
                    connected = true;
                } else if (err == ERROR_IO_PENDING) {
                    HANDLE waits[2] = {connectEvent, stopEvent};
                    const DWORD wr = ::WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                    if (wr == WAIT_OBJECT_0) {
                        DWORD dummy = 0;
                        connected = (::GetOverlappedResult(current, &ov, &dummy, FALSE) != FALSE);
                    } else {
                        ::CancelIoEx(current, &ov);
                        ::CloseHandle(current);
                        current = INVALID_HANDLE_VALUE;
                        break;
                    }
                }
            }

            if (!connected || stopping.load()) {
                if (current != INVALID_HANDLE_VALUE) {
                    ::CloseHandle(current);
                    current = INVALID_HANDLE_VALUE;
                }
                if (stopping.load()) break;
                continue;
            }

            joinFinished();

            auto conn = std::make_shared<PipeConn>();
            conn->pipe = current;
            conn->closeEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
            current = INVALID_HANDLE_VALUE;

            {
                std::lock_guard lock(mutex);
                if (stopping.load()) {
                    break;
                }
                conn->id = nextConnId++;
                conns.emplace(conn->id, conn);
            }
            conn->thread = std::thread([this, conn] { handleClient(conn); });
        }

        if (current != INVALID_HANDLE_VALUE) {
            ::CloseHandle(current);
        }
        if (connectEvent) {
            ::CloseHandle(connectEvent);
        }
    }
};

PipeServer::PipeServer() : impl_(std::make_unique<Impl>()) {}

PipeServer::~PipeServer() { stop(); }

bool PipeServer::start(std::string pipeName, Callbacks cb, std::string* error) {
    stop();

    impl_->pipeName = std::move(pipeName);
    impl_->pipeNameW = core::toWide(impl_->pipeName);
    impl_->cb = std::move(cb);
    impl_->stopEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!impl_->stopEvent) {
        if (error) *error = "CreateEventW failed";
        stop();
        return false;
    }

    impl_->sd = createCurrentUserSecurityDescriptor();
    if (!impl_->sd) {
        if (error) *error = "Failed to build security descriptor";
        stop();
        return false;
    }

    HANDLE first = impl_->createInstance(error);
    if (first == INVALID_HANDLE_VALUE) {
        stop();
        return false;
    }

    impl_->stopping.store(false);
    impl_->running.store(true);
    impl_->acceptThread = std::thread([this, first] { impl_->acceptLoop(first); });
    return true;
}

void PipeServer::stop() {
    impl_->stopping.store(true);
    impl_->running.store(false);
    if (impl_->stopEvent) {
        ::SetEvent(impl_->stopEvent);
    }

    std::vector<std::shared_ptr<PipeConn>> allConns;
    {
        std::lock_guard lock(impl_->mutex);
        for (auto& [id, c] : impl_->conns) {
            c->requestClose();
            allConns.push_back(c);
        }
        impl_->conns.clear();
        for (auto& c : impl_->finishedConns) allConns.push_back(c);
        impl_->finishedConns.clear();
    }

    if (impl_->acceptThread.joinable()) {
        impl_->acceptThread.join();
    }

    {
        std::lock_guard lock(impl_->mutex);
        for (auto& [id, c] : impl_->conns) {
            c->requestClose();
            allConns.push_back(c);
        }
        impl_->conns.clear();
        for (auto& c : impl_->finishedConns) allConns.push_back(c);
        impl_->finishedConns.clear();
    }
    for (auto& c : allConns) {
        if (c->thread.joinable()) c->thread.join();
    }

    if (impl_->stopEvent) {
        ::CloseHandle(impl_->stopEvent);
        impl_->stopEvent = nullptr;
    }
    if (impl_->sd) {
        ::LocalFree(impl_->sd);
        impl_->sd = nullptr;
    }
    impl_->cb = {};
}

const std::string& PipeServer::pipeName() const { return impl_->pipeName; }

bool PipeServer::running() const { return impl_->running.load(); }

bool PipeServer::sendLine(uint64_t connId, std::string_view line) {
    std::shared_ptr<PipeConn> conn;
    {
        std::lock_guard lock(impl_->mutex);
        auto it = impl_->conns.find(connId);
        if (it == impl_->conns.end()) return false;
        conn = it->second;
    }
    return conn->writeLine(line);
}

void PipeServer::closeConnection(uint64_t connId) {
    std::shared_ptr<PipeConn> conn;
    {
        std::lock_guard lock(impl_->mutex);
        auto it = impl_->conns.find(connId);
        if (it == impl_->conns.end()) return;
        conn = it->second;
    }
    conn->requestClose();
}

}  // namespace mcp
