#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <sddl.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "core/files.h"
#include "core/json.h"
#include "core/post.h"
#include "core/text.h"
#include "mcp/bridge.h"
#include "mcp/host.h"
#include "mcp/ide_lock.h"
#include "mcp/pipe.h"
#include "mcp/server.h"
#include "mcp/websocket.h"

using namespace std::chrono_literals;

namespace {

struct ScopedEnv {
    std::wstring name;
    bool hadOld = false;
    std::wstring oldVal;

    ScopedEnv(std::wstring n, const std::wstring& newVal) : name(std::move(n)) {
        DWORD len = ::GetEnvironmentVariableW(name.c_str(), nullptr, 0);
        if (len > 0) {
            hadOld = true;
            oldVal.resize(len);
            DWORD got = ::GetEnvironmentVariableW(name.c_str(), oldVal.data(), len);
            oldVal.resize(got);
        }
        ::SetEnvironmentVariableW(name.c_str(), newVal.empty() ? nullptr : newVal.c_str());
    }
    ~ScopedEnv() {
        ::SetEnvironmentVariableW(name.c_str(), hadOld ? oldVal.c_str() : nullptr);
    }
};

struct TempDir {
    std::filesystem::path path;
    explicit TempDir(const std::wstring& tag) {
        auto base = std::filesystem::temp_directory_path();
        path = base / (L"prestoide_mcp_test_" + tag + L"_" + std::to_wstring(::GetCurrentProcessId()));
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
        std::filesystem::create_directories(path, ec);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

SOCKET connectLoopback(uint16_t port) {
    SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    REQUIRE(s != INVALID_SOCKET);
    DWORD tv = 5000;
    ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
    ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    REQUIRE(::connect(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0);
    return s;
}

void sendAllRaw(SOCKET s, std::string_view data) {
    size_t sent = 0;
    while (sent < data.size()) {
        int n = ::send(s, data.data() + sent, static_cast<int>(data.size() - sent), 0);
        REQUIRE(n > 0);
        sent += static_cast<size_t>(n);
    }
}

std::string recvHttpResponse(SOCKET s) {
    std::string resp;
    char buf[1024];
    while (resp.find("\r\n\r\n") == std::string::npos) {
        int n = ::recv(s, buf, static_cast<int>(sizeof(buf)), 0);
        if (n <= 0) break;
        resp.append(buf, static_cast<size_t>(n));
    }
    return resp;
}

std::string makeClientFrame(uint8_t opcode, bool fin, std::string_view payload, bool force64Bit = false) {
    std::string out;
    out.push_back(static_cast<char>((fin ? 0x80u : 0x00u) | (opcode & 0x0Fu)));
    const size_t len = payload.size();
    if (!force64Bit && len <= 125u) {
        out.push_back(static_cast<char>(0x80u | len));
    } else if (!force64Bit && len <= 65535u) {
        out.push_back(static_cast<char>(0x80u | 126u));
        out.push_back(static_cast<char>((len >> 8) & 0xFFu));
        out.push_back(static_cast<char>(len & 0xFFu));
    } else {
        out.push_back(static_cast<char>(0x80u | 127u));
        const uint64_t len64 = static_cast<uint64_t>(len);
        for (int shift = 56; shift >= 0; shift -= 8) {
            out.push_back(static_cast<char>((len64 >> shift) & 0xFFu));
        }
    }
    const uint8_t mask[4] = {0x37, 0xFA, 0x21, 0x3D};
    for (uint8_t m : mask) out.push_back(static_cast<char>(m));
    const size_t start = out.size();
    out.append(payload);
    for (size_t i = 0; i < len; ++i) {
        out[start + i] = static_cast<char>(static_cast<uint8_t>(out[start + i]) ^ mask[i & 3u]);
    }
    return out;
}

struct ServerFrame {
    bool ok = false;
    bool fin = false;
    uint8_t opcode = 0;
    std::string payload;
};

// 低整合性のラベルを付けたパイプ (他人が先回りして作ったものの代わり)。DACL は現在のユーザーに全権
HANDLE createLowLabelPipe(const std::string& name) {
    HANDLE token = nullptr;
    REQUIRE(::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token));
    alignas(TOKEN_USER) BYTE buf[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    DWORD got = 0;
    REQUIRE(::GetTokenInformation(token, TokenUser, buf, sizeof(buf), &got));
    ::CloseHandle(token);
    LPWSTR sid = nullptr;
    REQUIRE(::ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buf)->User.Sid, &sid));
    const std::wstring sddl = std::wstring(L"D:(A;;GA;;;") + sid + L")S:(ML;;NW;;;LW)";
    ::LocalFree(sid);

    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, FALSE};
    REQUIRE(::ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
                                                                   &sa.lpSecurityDescriptor, nullptr));
    HANDLE h = ::CreateNamedPipeW(core::toWide(name).c_str(), PIPE_ACCESS_DUPLEX,
                                  PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, PIPE_UNLIMITED_INSTANCES, 4096,
                                  4096, 0, &sa);
    ::LocalFree(sa.lpSecurityDescriptor);
    REQUIRE(h != INVALID_HANDLE_VALUE);
    return h;
}

HANDLE openClient(const std::string& name) {
    return ::CreateFileW(core::toWide(name).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0,
                         nullptr);
}

ServerFrame recvServerFrame(SOCKET s) {
    ServerFrame f;
    auto readExact = [&](char* dst, size_t n) -> bool {
        size_t got = 0;
        while (got < n) {
            int r = ::recv(s, dst + got, static_cast<int>(n - got), 0);
            if (r <= 0) return false;
            got += static_cast<size_t>(r);
        }
        return true;
    };
    uint8_t hdr[2];
    if (!readExact(reinterpret_cast<char*>(hdr), 2)) return f;
    f.fin = (hdr[0] & 0x80u) != 0;
    f.opcode = static_cast<uint8_t>(hdr[0] & 0x0Fu);
    const uint8_t len7 = static_cast<uint8_t>(hdr[1] & 0x7Fu);
    uint64_t plen = len7;
    if (len7 == 126u) {
        uint8_t ext[2];
        if (!readExact(reinterpret_cast<char*>(ext), 2)) return f;
        plen = (static_cast<uint64_t>(ext[0]) << 8) | ext[1];
    } else if (len7 == 127u) {
        uint8_t ext[8];
        if (!readExact(reinterpret_cast<char*>(ext), 8)) return f;
        plen = 0;
        for (int i = 0; i < 8; ++i) plen = (plen << 8) | ext[i];
    }
    f.payload.resize(static_cast<size_t>(plen));
    if (plen > 0 && !readExact(f.payload.data(), static_cast<size_t>(plen))) return f;
    f.ok = true;
    return f;
}

}  // namespace

TEST_CASE("WebSocket: Sec-WebSocket-Accept の計算 (RFC 6455 の例)") {
    CHECK(mcp::computeWebSocketAccept("dGhlIHNhbXBsZSBub25jZQ==") == "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
}

TEST_CASE("WebSocket: 握手・認証・フレーム送受信・断片化・ping/pong・close") {
    mcp::WebSocketServer ws;
    std::mutex m;
    std::vector<std::string> received;
    std::atomic<int> opened{0};
    std::atomic<int> closed{0};

    mcp::WebSocketServer::Callbacks cb;
    cb.onOpen = [&](uint64_t) { ++opened; };
    cb.onMessage = [&](uint64_t cid, std::string_view text) {
        {
            std::lock_guard lock(m);
            received.emplace_back(text);
        }
        ws.sendText(cid, text);  // エコーバック
    };
    cb.onClose = [&](uint64_t) { ++closed; };

    std::string err;
    REQUIRE(ws.start("secret-token-123", std::move(cb), &err));
    REQUIRE(ws.port() != 0);

    SUBCASE("トークンなしは 401") {
        SOCKET s = connectLoopback(ws.port());
        sendAllRaw(s,
                   "GET / HTTP/1.1\r\n"
                   "Host: 127.0.0.1\r\n"
                   "Upgrade: websocket\r\n"
                   "Connection: Upgrade\r\n"
                   "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
                   "Sec-WebSocket-Version: 13\r\n\r\n");
        const std::string resp = recvHttpResponse(s);
        CHECK(resp.find("401 Unauthorized") != std::string::npos);
        ::closesocket(s);
    }

    SUBCASE("違うトークンも 401") {
        SOCKET s = connectLoopback(ws.port());
        sendAllRaw(s,
                   "GET / HTTP/1.1\r\n"
                   "Host: 127.0.0.1\r\n"
                   "Upgrade: websocket\r\n"
                   "Connection: Upgrade\r\n"
                   "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
                   "X-Claude-Code-Ide-Authorization: wrong-token\r\n"
                   "Sec-WebSocket-Version: 13\r\n\r\n");
        const std::string resp = recvHttpResponse(s);
        CHECK(resp.find("401 Unauthorized") != std::string::npos);
        ::closesocket(s);
    }

    SUBCASE("正常な握手・7bit/16bit/64bit 長・断片再構成・ping/pong・close") {
        SOCKET s = connectLoopback(ws.port());
        sendAllRaw(s,
                   "GET / HTTP/1.1\r\n"
                   "Host: 127.0.0.1\r\n"
                   "Upgrade: websocket\r\n"
                   "Connection: Upgrade\r\n"
                   "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
                   "Sec-WebSocket-Protocol: mcp\r\n"
                   "X-Claude-Code-Ide-Authorization: secret-token-123\r\n"
                   "Sec-WebSocket-Version: 13\r\n\r\n");
        const std::string resp = recvHttpResponse(s);
        CHECK(resp.find("101 Switching Protocols") != std::string::npos);
        CHECK(resp.find("Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=") != std::string::npos);
        CHECK(resp.find("Sec-WebSocket-Protocol: mcp") != std::string::npos);

        // 7-bit 長テキスト
        sendAllRaw(s, makeClientFrame(0x1, true, "hello"));
        auto f1 = recvServerFrame(s);
        REQUIRE(f1.ok);
        CHECK(f1.opcode == 0x1);
        CHECK(f1.payload == "hello");

        // 16-bit 長テキスト (2000 バイト)
        const std::string med(2000, 'M');
        sendAllRaw(s, makeClientFrame(0x1, true, med));
        auto f2 = recvServerFrame(s);
        REQUIRE(f2.ok);
        CHECK(f2.payload == med);

        // 64-bit 長テキスト (75,000 バイト)
        const std::string big(75000, 'B');
        sendAllRaw(s, makeClientFrame(0x1, true, big));
        auto f3 = recvServerFrame(s);
        REQUIRE(f3.ok);
        CHECK(f3.payload == big);

        // 断片化メッセージの再構成 (途中に ping を挟む)
        sendAllRaw(s, makeClientFrame(0x1, false, "part1-"));
        sendAllRaw(s, makeClientFrame(0x9, true, "ping-data"));
        auto pong = recvServerFrame(s);
        REQUIRE(pong.ok);
        CHECK(pong.opcode == 0xA);
        CHECK(pong.payload == "ping-data");

        sendAllRaw(s, makeClientFrame(0x0, false, "part2-"));
        sendAllRaw(s, makeClientFrame(0x0, true, "part3"));
        auto f4 = recvServerFrame(s);
        REQUIRE(f4.ok);
        CHECK(f4.opcode == 0x1);
        CHECK(f4.payload == "part1-part2-part3");

        // Close
        const char closePayload[2] = {0x03, static_cast<char>(0xE8)};  // 1000
        sendAllRaw(s, makeClientFrame(0x8, true, std::string_view(closePayload, 2)));
        auto f5 = recvServerFrame(s);
        REQUIRE(f5.ok);
        CHECK(f5.opcode == 0x8);
        ::closesocket(s);

        const auto deadline = std::chrono::steady_clock::now() + 2s;
        while (closed.load() == 0 && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(5ms);
        }
        CHECK(opened.load() == 1);
        CHECK(closed.load() == 1);
    }

    ws.stop();
}

TEST_CASE("MCP Server: initialize・tools/list・非同期 tools/call・ping 並行・切断後無視・エラー") {
    core::EventQueue eq;
    mcp::Server server(eq.poster(), "1.2.3");

    std::atomic<int> clientChanges{0};
    server.setOnClientsChanged([&] { ++clientChanges; });

    const auto ownerThreadId = std::this_thread::get_id();
    mcp::Respond savedRespond;
    std::atomic<bool> calledOnOwner{false};
    std::atomic<bool> slowStarted{false};

    server.registerTool(mcp::Tool{
        .name = "slowTool",
        .description = "waits for user",
        .inputSchema = json::Value::makeObject().set("type", "object"),
        .call = [&](const json::Value& args, mcp::Respond respond) {
            calledOnOwner.store(std::this_thread::get_id() == ownerThreadId);
            CHECK(args["item"].str() == "diff1");
            savedRespond = std::move(respond);
            slowStarted.store(true);
        },
    });

    std::mutex outMutex;
    std::vector<json::Value> outMsgs;
    auto cid = server.attach(mcp::TransportKind::WebSocket, [&](std::string_view msg) {
        std::lock_guard lock(outMutex);
        outMsgs.push_back(json::parse(msg));
        return true;
    });

    auto takeMsgs = [&] {
        std::lock_guard lock(outMutex);
        auto copy = std::move(outMsgs);
        outMsgs.clear();
        return copy;
    };

    // initialize (2024-11-05)
    server.receive(cid, R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2024-11-05","clientInfo":{"name":"claude-code","version":"1.0"}}})");
    auto msgs = takeMsgs();
    REQUIRE(msgs.size() == 1);
    CHECK(msgs[0]["id"].integer() == 1);
    CHECK(msgs[0]["result"]["protocolVersion"].str() == "2024-11-05");
    CHECK(msgs[0]["result"]["serverInfo"]["name"].str() == "PrestoIDE");
    CHECK(msgs[0]["result"]["serverInfo"]["version"].str() == "1.2.3");
    CHECK(msgs[0]["result"]["capabilities"]["tools"]["listChanged"].truthy(true) == false);

    // 未知の protocolVersion は 2025-03-26 にフォールバック
    server.receive(cid, R"({"jsonrpc":"2.0","id":10,"method":"initialize","params":{"protocolVersion":"2099-01-01"}})");
    msgs = takeMsgs();
    REQUIRE(msgs.size() == 1);
    CHECK(msgs[0]["result"]["protocolVersion"].str() == "2025-03-26");

    // notifications/initialized は応答なし
    server.receive(cid, R"({"jsonrpc":"2.0","method":"notifications/initialized"})");
    CHECK(takeMsgs().empty());

    // clients() と onClientsChanged
    REQUIRE(eq.runUntil([&] { return clientChanges.load() >= 2; }, 2s));
    auto cl = server.clients();
    REQUIRE(cl.size() == 1);
    CHECK(cl[0].name == "claude-code");
    CHECK(cl[0].transport == mcp::TransportKind::WebSocket);

    // tools/list
    server.receive(cid, R"({"jsonrpc":"2.0","id":2,"method":"tools/list","params":{}})");
    msgs = takeMsgs();
    REQUIRE(msgs.size() == 1);
    REQUIRE(msgs[0]["result"]["tools"].isArray());
    REQUIRE(msgs[0]["result"]["tools"].array.size() == 1);
    CHECK(msgs[0]["result"]["tools"].array[0]["name"].str() == "slowTool");

    // tools/call (非同期)
    server.receive(cid, R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"slowTool","arguments":{"item":"diff1"}}})");
    REQUIRE(eq.runUntil([&] { return slowStarted.load(); }, 2s));
    CHECK(calledOnOwner.load());
    CHECK(takeMsgs().empty());  // まだ応答していない

    // 待機中に ping が即座に返る
    server.receive(cid, R"({"jsonrpc":"2.0","id":4,"method":"ping"})");
    msgs = takeMsgs();
    REQUIRE(msgs.size() == 1);
    CHECK(msgs[0]["id"].integer() == 4);
    CHECK(msgs[0]["result"].isObject());

    // 別スレッドから respond を 2 回呼ぶ -> 1 回目だけ送信、2 回目は無視
    std::thread responder([&] {
        savedRespond(mcp::ToolResult::okText("FILE_SAVED"));
        savedRespond(mcp::ToolResult::okText("SECOND_IGNORED"));
    });
    responder.join();
    msgs = takeMsgs();
    REQUIRE(msgs.size() == 1);
    CHECK(msgs[0]["id"].integer() == 3);
    CHECK(msgs[0]["result"]["isError"].truthy(true) == false);
    REQUIRE(msgs[0]["result"]["content"].array.size() == 1);
    CHECK(msgs[0]["result"]["content"].array[0]["text"].str() == "FILE_SAVED");

    // 未知のメソッド (-32601) と壊れた JSON (-32700)
    server.receive(cid, R"({"jsonrpc":"2.0","id":5,"method":"no/such"})");
    server.receive(cid, R"({broken json)");
    msgs = takeMsgs();
    REQUIRE(msgs.size() == 2);
    CHECK(msgs[0]["error"]["code"].integer() == -32601);
    CHECK(msgs[1]["error"]["code"].integer() == -32700);

    // notifyAll
    server.notifyAll("selection_changed", json::Value::makeObject().set("text", "abc"));
    msgs = takeMsgs();
    REQUIRE(msgs.size() == 1);
    CHECK(msgs[0]["method"].str() == "selection_changed");
    CHECK(msgs[0]["params"]["text"].str() == "abc");
    CHECK(msgs[0].find("id") == nullptr);

    // 切断後の respond は無視される
    slowStarted.store(false);
    server.receive(cid, R"({"jsonrpc":"2.0","id":6,"method":"tools/call","params":{"name":"slowTool","arguments":{"item":"diff1"}}})");
    REQUIRE(eq.runUntil([&] { return slowStarted.load(); }, 2s));
    server.detach(cid);
    savedRespond(mcp::ToolResult::okText("AFTER_DETACH"));
    CHECK(takeMsgs().empty());
    CHECK(server.clients().empty());
}

TEST_CASE("パイプ名ハッシュ: 大文字小文字・末尾区切り・スラッシュの違いを吸収する") {
    const std::string a = mcp::pipeNameForFolder(R"(C:\Users\Test\MyProject)");
    const std::string b = mcp::pipeNameForFolder(R"(c:\users\test\myproject\)");
    const std::string c = mcp::pipeNameForFolder(R"(C:/Users/Test/MyProject/)");
    const std::string d = mcp::pipeNameForFolder(R"(C:\Users\Test\OtherProject)");

    CHECK(a.starts_with(R"(\\.\pipe\PrestoIDE-mcp-)"));
    CHECK(a.size() == std::string(R"(\\.\pipe\PrestoIDE-mcp-)").size() + 16);
    CHECK(a == b);
    CHECK(a == c);
    CHECK(a != d);
}

TEST_CASE("名前付きパイプと橋渡し: initialize 往復と未起動時のエラー応答") {
    TempDir tmp(L"pipe_bridge");
    const auto subDir = tmp.path / L"nested" / L"child";
    std::filesystem::create_directories(subDir);

    // PRESTOIDE_MCP_PIPE がテスト環境に万一あっても外す
    ScopedEnv clearPipeEnv(L"PRESTOIDE_MCP_PIPE", L"");

    SUBCASE("パイプサーバーへ親ディレクトリ探索でつながり initialize が往復する") {
        core::EventQueue eq;
        mcp::Server server(eq.poster(), "0.9.0");
        mcp::PipeServer pipe;
        std::mutex mapM;
        std::map<uint64_t, mcp::ConnectionId> pidMap;

        mcp::PipeServer::Callbacks cb;
        cb.onOpen = [&](uint64_t pid) {
            auto sid = server.attach(mcp::TransportKind::NamedPipe,
                                     [&pipe, pid](std::string_view line) { return pipe.sendLine(pid, line); });
            std::lock_guard lock(mapM);
            pidMap[pid] = sid;
        };
        cb.onMessage = [&](uint64_t pid, std::string_view line) {
            mcp::ConnectionId sid = 0;
            {
                std::lock_guard lock(mapM);
                sid = pidMap[pid];
            }
            server.receive(sid, line);
        };
        cb.onClose = [&](uint64_t pid) {
            mcp::ConnectionId sid = 0;
            {
                std::lock_guard lock(mapM);
                auto it = pidMap.find(pid);
                if (it == pidMap.end()) return;
                sid = it->second;
                pidMap.erase(it);
            }
            server.detach(sid);
        };

        std::string err;
        REQUIRE(pipe.start(mcp::pipeNameForFolder(tmp.path), std::move(cb), &err));

        // 匿名パイプで疑似 stdin / stdout を作る
        HANDLE inRead = nullptr, inWrite = nullptr;
        HANDLE outRead = nullptr, outWrite = nullptr;
        REQUIRE(::CreatePipe(&inRead, &inWrite, nullptr, 0));
        REQUIRE(::CreatePipe(&outRead, &outWrite, nullptr, 0));

        int bridgeRc = -1;
        std::thread bridgeThread([&] {
            bridgeRc = mcp::runBridgeWithHandles(subDir, inRead, outWrite);
            ::CloseHandle(outWrite);
        });

        const std::string req =
            R"({"jsonrpc":"2.0","id":7,"method":"initialize","params":{"protocolVersion":"2025-03-26","clientInfo":{"name":"agy"}}})"
            "\n";
        DWORD written = 0;
        REQUIRE(::WriteFile(inWrite, req.data(), static_cast<DWORD>(req.size()), &written, nullptr));

        // 1 行読む (応答を受け取ってから stdin を閉じる)
        std::string out;
        char buf[1024];
        DWORD got = 0;
        while (::ReadFile(outRead, buf, static_cast<DWORD>(sizeof(buf)), &got, nullptr) && got > 0) {
            out.append(buf, got);
            if (out.find('\n') != std::string::npos) break;
        }
        ::CloseHandle(inWrite);
        ::CloseHandle(outRead);
        bridgeThread.join();
        ::CloseHandle(inRead);
        pipe.stop();

        REQUIRE(!out.empty());
        const auto nl = out.find('\n');
        const json::Value resp = json::parse(out.substr(0, nl));
        CHECK(resp["id"].integer() == 7);
        CHECK(resp["result"]["serverInfo"]["name"].str() == "PrestoIDE");
        CHECK(resp["result"]["protocolVersion"].str() == "2025-03-26");
        CHECK(bridgeRc == 0);
    }

    SUBCASE("開いていないフォルダでは initialize にエラー応答を返して終わる") {
        HANDLE inRead = nullptr, inWrite = nullptr;
        HANDLE outRead = nullptr, outWrite = nullptr;
        REQUIRE(::CreatePipe(&inRead, &inWrite, nullptr, 0));
        REQUIRE(::CreatePipe(&outRead, &outWrite, nullptr, 0));

        int bridgeRc = 0;
        std::thread bridgeThread([&] {
            bridgeRc = mcp::runBridgeWithHandles(subDir, inRead, outWrite);
            ::CloseHandle(outWrite);
        });

        const std::string req = R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{}})" "\n";
        DWORD written = 0;
        REQUIRE(::WriteFile(inWrite, req.data(), static_cast<DWORD>(req.size()), &written, nullptr));
        ::CloseHandle(inWrite);

        std::string out;
        char buf[1024];
        DWORD got = 0;
        while (::ReadFile(outRead, buf, static_cast<DWORD>(sizeof(buf)), &got, nullptr) && got > 0) {
            out.append(buf, got);
        }
        ::CloseHandle(outRead);
        ::CloseHandle(inRead);
        bridgeThread.join();

        REQUIRE(!out.empty());
        const json::Value resp = json::parse(out.substr(0, out.find('\n')));
        CHECK(resp["id"].integer() == 1);
        CHECK(resp["error"]["code"].integer() == -32000);
        const std::string msg = resp["error"]["message"].str();
        CHECK(msg.find("PrestoIDE でこのフォルダが開かれていません") != std::string::npos);
        CHECK(msg.find("not open in PrestoIDE") != std::string::npos);
        CHECK(bridgeRc != 0);
    }
}

TEST_CASE("パイプの横取り: 自分のパイプは信頼し、同じ名前を 2 つのサーバーで使える") {
    TempDir tmp(L"pipe_trust");
    const std::string name = mcp::pipeNameForFolder(tmp.path);
    mcp::PipeServer first;
    mcp::PipeServer second;  // 同じフォルダーの 2 つ目のウィンドウ
    std::string err;
    REQUIRE(first.start(name, {}, &err));
    REQUIRE(second.start(name, {}, &err));

    HANDLE client = openClient(name);
    REQUIRE(client != INVALID_HANDLE_VALUE);
    CHECK(mcp::isTrustedPipe(client));
    ::CloseHandle(client);
    CHECK_FALSE(mcp::isTrustedPipe(INVALID_HANDLE_VALUE));
}

TEST_CASE("パイプの横取り: 低整合性のパイプには、サーバーは加わらず、橋渡しはつながない") {
    TempDir tmp(L"pipe_squat");
    const std::string name = mcp::pipeNameForFolder(tmp.path);
    HANDLE squatter = createLowLabelPipe(name);

    SUBCASE("信頼せず、サーバーは開始に失敗する") {
        CHECK_FALSE(mcp::isTrustedPipe(squatter));
        mcp::PipeServer server;
        std::string err;
        CHECK_FALSE(server.start(name, {}, &err));
        CHECK(err.find("untrusted") != std::string::npos);
        CHECK_FALSE(server.running());
    }

    SUBCASE("PRESTOIDE_MCP_PIPE で指されても、橋渡しは何も送らない") {
        ScopedEnv pipeEnv(L"PRESTOIDE_MCP_PIPE", core::toWide(name));
        HANDLE inRead = nullptr, inWrite = nullptr;
        HANDLE outRead = nullptr, outWrite = nullptr;
        REQUIRE(::CreatePipe(&inRead, &inWrite, nullptr, 0));
        REQUIRE(::CreatePipe(&outRead, &outWrite, nullptr, 0));
        const std::string req = R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{}})" "\n";
        DWORD written = 0;
        REQUIRE(::WriteFile(inWrite, req.data(), static_cast<DWORD>(req.size()), &written, nullptr));
        ::CloseHandle(inWrite);

        // 応答は小さく匿名パイプのバッファに収まるので、同じスレッドで呼ぶ
        CHECK(mcp::runBridgeWithHandles(tmp.path, inRead, outWrite) != 0);
        ::CloseHandle(outWrite);

        char buf[1024];
        DWORD got = 0;
        REQUIRE(::ReadFile(outRead, buf, static_cast<DWORD>(sizeof(buf)), &got, nullptr));
        CHECK(std::string(buf, got).find("not open in PrestoIDE") != std::string::npos);
        ::CloseHandle(outRead);
        ::CloseHandle(inRead);

        DWORD available = 0;
        ::PeekNamedPipe(squatter, nullptr, 0, nullptr, &available, nullptr);
        CHECK(available == 0);
    }

    SUBCASE("Host は別の名前で起動する") {
        ScopedEnv env(L"CLAUDE_CONFIG_DIR", tmp.path.wstring());
        core::EventQueue eq;
        mcp::Host host(eq.poster(), "0.1.10");
        const auto res = host.start({tmp.path});
        REQUIRE(res.ok);
        CHECK(res.pipeName.starts_with(name + "-"));
        CHECK(res.pipeName.size() == name.size() + 33);
        CHECK(host.terminalEnv().back().second == res.pipeName);

        HANDLE client = openClient(res.pipeName);
        REQUIRE(client != INVALID_HANDLE_VALUE);
        CHECK(mcp::isTrustedPipe(client));
        ::CloseHandle(client);
        host.stop();
    }

    ::CloseHandle(squatter);
}

TEST_CASE("lock ファイル: 一時 CLAUDE_CONFIG_DIR への書き出し・更新・破棄時削除") {
    TempDir tmp(L"ide_lock");
    ScopedEnv env(L"CLAUDE_CONFIG_DIR", tmp.path.wstring());

    const std::string token = mcp::generateAuthToken();
    REQUIRE(token.size() == 36);
    CHECK(token[8] == '-');
    CHECK(token[13] == '-');
    CHECK(token[14] == '4');
    CHECK(token[18] == '-');
    CHECK((token[19] == '8' || token[19] == '9' || token[19] == 'a' || token[19] == 'b'));
    CHECK(token[23] == '-');

    // 別の IDE の lock ファイルは消さないことを確認するためのダミー
    const auto otherFile = tmp.path / L"ide" / L"99999.lock";
    std::filesystem::create_directories(otherFile.parent_path());
    REQUIRE(core::writeFileAtomic(otherFile, "{}"));

    std::filesystem::path lockPath;
    {
        mcp::IdeLockFile lock;
        std::string err;
        REQUIRE(lock.create(54321, {tmp.path / L"repo1"}, token, &err));
        lockPath = lock.path();
        CHECK(lockPath == tmp.path / L"ide" / L"54321.lock");
        REQUIRE(std::filesystem::exists(lockPath));

        auto raw = core::readFile(lockPath);
        REQUIRE(raw.has_value());
        json::Value doc = json::parse(*raw);
        CHECK(doc["pid"].integer() == static_cast<int>(::GetCurrentProcessId()));
        CHECK(doc["ideName"].str() == "PrestoIDE");
        CHECK(doc["transport"].str() == "ws");
        CHECK(doc["runningInWindows"].truthy(false) == true);
        CHECK(doc["authToken"].str() == token);
        REQUIRE(doc["workspaceFolders"].array.size() == 1);

        // workspaceFolders の更新
        REQUIRE(lock.updateFolders({tmp.path / L"repo1", tmp.path / L"repo2"}, &err));
        raw = core::readFile(lockPath);
        REQUIRE(raw.has_value());
        doc = json::parse(*raw);
        REQUIRE(doc["workspaceFolders"].array.size() == 2);
    }

    CHECK_FALSE(std::filesystem::exists(lockPath));
    CHECK(std::filesystem::exists(otherFile));
}

TEST_CASE("Host: まとめて起動・環境変数・停止") {
    TempDir tmp(L"host");
    ScopedEnv env(L"CLAUDE_CONFIG_DIR", tmp.path.wstring());

    core::EventQueue eq;
    mcp::Host host(eq.poster(), "0.1.10");
    auto res = host.start({tmp.path});
    REQUIRE(res.ok);
    CHECK(res.port != 0);
    CHECK(res.authToken.size() == 36);
    CHECK(res.pipeName == mcp::pipeNameForFolder(tmp.path));

    const auto lockPath = tmp.path / L"ide" / (std::to_wstring(res.port) + L".lock");
    CHECK(std::filesystem::exists(lockPath));

    auto tenv = host.terminalEnv();
    CHECK(tenv.size() == 3);
    CHECK(tenv[0] == std::pair<std::string, std::string>{"CLAUDE_CODE_SSE_PORT", std::to_string(res.port)});
    CHECK(tenv[1] == std::pair<std::string, std::string>{"ENABLE_IDE_INTEGRATION", "true"});
    CHECK(tenv[2] == std::pair<std::string, std::string>{"PRESTOIDE_MCP_PIPE", res.pipeName});

    host.stop();
    CHECK_FALSE(std::filesystem::exists(lockPath));
    CHECK_FALSE(host.running());
}

TEST_CASE("接続の ID: サーバーをまたいで重ならず、道具には呼び出した接続が渡る") {
    mcp::Server a({}), b({});
    const auto send = [](std::string_view) { return true; };
    const auto ida = a.attach(mcp::TransportKind::WebSocket, send);
    const auto idb = b.attach(mcp::TransportKind::Other, send);
    CHECK(ida != idb);
    CHECK(mcp::Server::connected(ida));
    CHECK(mcp::Server::connected(idb));

    mcp::ConnectionId seen = 0;
    a.registerTool({.name = "who", .callFrom = [&](mcp::ConnectionId caller, const json::Value&, mcp::Respond) { seen = caller; }});
    a.receive(ida, R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"who"}})");
    CHECK(seen == ida);

    a.detach(ida);
    CHECK_FALSE(mcp::Server::connected(ida));
    CHECK(mcp::Server::connected(idb));
    {
        mcp::Server c({});
        const auto idc = c.attach(mcp::TransportKind::Other, send);
        CHECK(mcp::Server::connected(idc));
        seen = idc;
    }
    CHECK_FALSE(mcp::Server::connected(seen));
}

TEST_CASE("名前付きパイプ: 大きい 1 行は時間をかけずに届き、上限を超える行は接続を切る") {
    TempDir tmp(L"pipe_big");
    const std::string name = mcp::pipeNameForFolder(tmp.path);
    mcp::PipeServer pipe;
    std::atomic<size_t> received{0};
    std::atomic<int> messages{0};
    std::atomic<bool> closed{false};
    mcp::PipeServer::Callbacks cb;
    cb.onMessage = [&](uint64_t, std::string_view line) {
        received = line.size();
        ++messages;
    };
    cb.onClose = [&](uint64_t) { closed = true; };
    std::string err;
    REQUIRE(pipe.start(name, std::move(cb), &err));

    HANDLE client = openClient(name);
    REQUIRE(client != INVALID_HANDLE_VALUE);
    const auto write = [&](const std::string& data) {
        size_t at = 0;
        while (at < data.size()) {
            DWORD n = 0;
            const DWORD chunk = static_cast<DWORD>(std::min<size_t>(data.size() - at, 1u << 20));
            if (!::WriteFile(client, data.data() + at, chunk, &n, nullptr) || n == 0) return false;
            at += n;
        }
        return true;
    };
    const auto waitFor = [](auto done) {
        for (int i = 0; i < 1500 && !done(); ++i) std::this_thread::sleep_for(10ms);
        return done();
    };

    const auto start = std::chrono::steady_clock::now();
    REQUIRE(write(std::string(32u << 20, 'x') + "\nsmall\n"));
    REQUIRE(waitFor([&] { return messages.load() == 2; }));
    CHECK(std::chrono::steady_clock::now() - start < 10s);
    CHECK(received.load() == 5);
    CHECK_FALSE(closed.load());

    write(std::string(mcp::kMaxLineBytes + (1u << 20), 'y'));  // 途中で切られて失敗してよい
    CHECK(waitFor([&] { return closed.load(); }));
    CHECK(messages.load() == 2);
    ::CloseHandle(client);
    pipe.stop();
}

TEST_CASE("WebSocket: 何も送らない接続が上限まで来たら、その先は切る。空けばまた受ける") {
    mcp::WebSocketServer ws;
    std::string err;
    REQUIRE(ws.start("secret-token-123", {}, &err));
    const auto refused = [](SOCKET s) {  // 300 ms のうちに切られたか
        DWORD ms = 300;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&ms), sizeof ms);
        char c;
        const int n = recv(s, &c, 1, 0);
        return n == 0 || (n < 0 && WSAGetLastError() != WSAETIMEDOUT);
    };
    std::vector<SOCKET> idle;
    for (int i = 0; i < 64; ++i) idle.push_back(connectLoopback(ws.port()));
    CHECK_FALSE(refused(idle.back()));
    const SOCKET extra = connectLoopback(ws.port());
    CHECK(refused(extra));
    closesocket(extra);
    for (const SOCKET s : idle) closesocket(s);
    bool accepted = false;
    for (int i = 0; i < 50 && !accepted; ++i) {
        const SOCKET s = connectLoopback(ws.port());
        accepted = !refused(s);
        closesocket(s);
        if (!accepted) Sleep(50);
    }
    CHECK(accepted);
}

TEST_CASE("WebSocket: 上限を超える長さを名乗るフレームは、本文を待たずに 1009 で切る") {
    mcp::WebSocketServer ws;
    std::atomic<bool> closed{false};
    mcp::WebSocketServer::Callbacks cb;
    cb.onClose = [&](uint64_t) { closed = true; };
    std::string err;
    REQUIRE(ws.start("tok", std::move(cb), &err));
    SOCKET s = connectLoopback(ws.port());
    sendAllRaw(s,
               "GET / HTTP/1.1\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: "
               "dGhlIHNhbXBsZSBub25jZQ==\r\nx-claude-code-ide-authorization: tok\r\n\r\n");
    REQUIRE(recvHttpResponse(s).find("101") != std::string::npos);
    // テキストフレーム、マスクあり、長さ 64 MiB + 1
    const char header[] = {'\x81', '\xFF', 0, 0, 0, 0, '\x04', 0, 0, '\x01'};
    sendAllRaw(s, std::string_view(header, sizeof(header)));
    const ServerFrame f = recvServerFrame(s);
    CHECK(f.opcode == 0x8);
    REQUIRE(f.payload.size() >= 2);
    CHECK(static_cast<uint8_t>(f.payload[0]) == 0x03);
    CHECK(static_cast<uint8_t>(f.payload[1]) == 0xF1);
    ::closesocket(s);
    ws.stop();
}
