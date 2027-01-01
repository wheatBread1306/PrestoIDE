#include "mcp/bridge.h"

#include <atomic>
#include <chrono>
#include <string>
#include <thread>

#include "core/i18n.h"
#include "core/json.h"
#include "core/text.h"
#include "mcp/pipe.h"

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

HANDLE tryOpenPipe(const std::wstring& pipeNameW) {
    for (int attempt = 0; attempt < 2; ++attempt) {
        HANDLE h = ::CreateFileW(
            pipeNameW.c_str(),
            GENERIC_READ | GENERIC_WRITE,
            0,
            nullptr,
            OPEN_EXISTING,
            // 相手には身元の確認だけを許す (なりすましたサーバーに権限を借りさせない)
            FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION,
            nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            if (isTrustedPipe(h)) return h;
            ::CloseHandle(h);  // 偽のサーバーには何も送らない
            break;
        }
        const DWORD err = ::GetLastError();
        if (err == ERROR_PIPE_BUSY && attempt == 0) {
            if (!::WaitNamedPipeW(pipeNameW.c_str(), 2000)) break;
            continue;
        }
        break;
    }
    return INVALID_HANDLE_VALUE;
}

HANDLE findAndOpenPipe(const std::filesystem::path& cwd) {
    const std::wstring envPipe = getEnvWide(L"PRESTOIDE_MCP_PIPE");
    if (!envPipe.empty()) {
        return tryOpenPipe(envPipe);
    }

    std::error_code ec;
    std::filesystem::path cur = std::filesystem::weakly_canonical(cwd, ec);
    if (ec || cur.empty()) {
        ec.clear();
        cur = std::filesystem::absolute(cwd, ec).lexically_normal();
    }

    while (!cur.empty()) {
        const std::string name = pipeNameForFolder(cur);
        HANDLE h = tryOpenPipe(core::toWide(name));
        if (h != INVALID_HANDLE_VALUE) return h;

        const std::filesystem::path parent = cur.parent_path();
        if (parent == cur) break;
        cur = parent;
    }
    return INVALID_HANDLE_VALUE;
}

bool writeAllSync(HANDLE h, const char* data, size_t len) {
    size_t offset = 0;
    while (offset < len) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - offset, 1u << 20));
        DWORD written = 0;
        if (!::WriteFile(h, data + offset, chunk, &written, nullptr) || written == 0) {
            return false;
        }
        offset += written;
    }
    return true;
}

bool writeAllOverlapped(HANDLE h, HANDLE ev, const char* data, size_t len) {
    size_t offset = 0;
    while (offset < len) {
        OVERLAPPED ov{};
        ov.hEvent = ev;
        ::ResetEvent(ev);
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - offset, 1u << 20));
        DWORD written = 0;
        if (!::WriteFile(h, data + offset, chunk, &written, &ov)) {
            if (::GetLastError() != ERROR_IO_PENDING) return false;
            if (!::GetOverlappedResult(h, &ov, &written, TRUE)) return false;
        }
        if (written == 0) return false;
        offset += written;
    }
    return true;
}

int replyNotFound(HANDLE inHandle, HANDLE outHandle) {
    std::string buf;
    char chunk[1024];
    DWORD readBytes = 0;
    while (::ReadFile(inHandle, chunk, static_cast<DWORD>(sizeof(chunk)), &readBytes, nullptr) && readBytes > 0) {
        size_t from = buf.size();
        buf.append(chunk, readBytes);
        size_t nl = std::string::npos;
        while ((nl = buf.find('\n', from)) != std::string::npos) {
            std::string line = buf.substr(0, nl);
            buf.erase(0, nl + 1);
            from = 0;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty()) continue;

            try {
                const json::Value msg = json::parse(line);
                if (msg.isObject()) {
                    const json::Value* idVal = msg.find("id");
                    if (idVal) {
                        json::Value errResp =
                            json::Value::makeObject()
                                .set("jsonrpc", "2.0")
                                .set("id", *idVal)
                                .set("error",
                                     json::Value::makeObject()
                                         .set("code", -32000)
                                         .set("message",
                                              core::tr("PrestoIDE でこのフォルダが開かれていません / This folder is not open in PrestoIDE")));
                        const std::string out = json::dump(errResp) + "\n";
                        writeAllSync(outHandle, out.data(), out.size());
                        return 1;
                    }
                }
            } catch (...) {
                // 壊れた行は無視して次を待つ
            }
        }
        if (buf.size() > kMaxLineBytes) break;  // 改行の無い入力をためこまない
    }
    return 1;
}

}  // namespace

int runBridge(const std::filesystem::path& cwd) {
    HANDLE inH = ::GetStdHandle(STD_INPUT_HANDLE);
    HANDLE outH = ::GetStdHandle(STD_OUTPUT_HANDLE);
    if (!inH || inH == INVALID_HANDLE_VALUE || !outH || outH == INVALID_HANDLE_VALUE) {
        return 1;
    }
    return runBridgeWithHandles(cwd, inH, outH);
}

int runBridgeWithHandles(const std::filesystem::path& cwd, HANDLE inHandle, HANDLE outHandle) {
    if (!inHandle || inHandle == INVALID_HANDLE_VALUE || !outHandle || outHandle == INVALID_HANDLE_VALUE) {
        return 1;
    }

    HANDLE pipe = findAndOpenPipe(cwd);
    if (pipe == INVALID_HANDLE_VALUE) {
        return replyNotFound(inHandle, outHandle);
    }

    HANDLE stopEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stopEvent) {
        ::CloseHandle(pipe);
        return 1;
    }

    std::atomic<bool> stop{false};
    std::atomic<bool> inThreadDone{false};

    // stdin -> pipe
    std::thread inThread([&] {
        HANDLE writeEv = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
        char buf[4096];
        while (!stop.load()) {
            DWORD bytesRead = 0;
            if (!::ReadFile(inHandle, buf, static_cast<DWORD>(sizeof(buf)), &bytesRead, nullptr) || bytesRead == 0) {
                break;
            }
            if (stop.load()) break;
            if (!writeEv || !writeAllOverlapped(pipe, writeEv, buf, bytesRead)) {
                break;
            }
        }
        if (writeEv) ::CloseHandle(writeEv);
        stop.store(true);
        ::SetEvent(stopEvent);
        ::CancelIoEx(pipe, nullptr);
        inThreadDone.store(true);
    });

    // pipe -> stdout
    HANDLE readEv = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (readEv) {
        char buf[4096];
        while (!stop.load()) {
            OVERLAPPED ov{};
            ov.hEvent = readEv;
            ::ResetEvent(readEv);
            DWORD bytesRead = 0;
            if (!::ReadFile(pipe, buf, static_cast<DWORD>(sizeof(buf)), &bytesRead, &ov)) {
                const DWORD err = ::GetLastError();
                if (err != ERROR_IO_PENDING) break;
                HANDLE waits[2] = {readEv, stopEvent};
                const DWORD wr = ::WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                if (wr != WAIT_OBJECT_0) {
                    ::CancelIoEx(pipe, &ov);
                    break;
                }
                if (!::GetOverlappedResult(pipe, &ov, &bytesRead, FALSE)) break;
            }
            if (bytesRead == 0) break;
            if (!writeAllSync(outHandle, buf, bytesRead)) break;
        }
        ::CloseHandle(readEv);
    }

    stop.store(true);
    ::SetEvent(stopEvent);
    ::CancelIoEx(pipe, nullptr);
    ::CloseHandle(pipe);

    // stdin 側が ReadFile で待っている場合に割り込んで終わらせる
    HANDLE nativeThread = static_cast<HANDLE>(inThread.native_handle());
    while (!inThreadDone.load()) {
        ::CancelSynchronousIo(nativeThread);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    inThread.join();
    ::CloseHandle(stopEvent);
    return 0;
}

}  // namespace mcp
