#include "mcp/websocket.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace mcp {

namespace {

constexpr size_t kMaxMessageBytes = 64u * 1024u * 1024u;  // 64 MB
constexpr size_t kMaxHandshakeBytes = 16u * 1024u;
// 同時の接続の数。トークンを確かめる前の接続もスレッドを 1 本使うので、つなぎ続けられても増やし続けない
constexpr size_t kMaxConnections = 64;
constexpr auto kPingInterval = std::chrono::seconds(30);
constexpr std::string_view kWsGuid = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

std::string base64Encode(const uint8_t* data, size_t len) {
    static constexpr char kTable[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        const uint32_t b0 = data[i];
        const uint32_t b1 = (i + 1 < len) ? data[i + 1] : 0u;
        const uint32_t b2 = (i + 2 < len) ? data[i + 2] : 0u;
        const uint32_t triple = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(kTable[(triple >> 18) & 0x3Fu]);
        out.push_back(kTable[(triple >> 12) & 0x3Fu]);
        out.push_back((i + 1 < len) ? kTable[(triple >> 6) & 0x3Fu] : '=');
        out.push_back((i + 2 < len) ? kTable[triple & 0x3Fu] : '=');
    }
    return out;
}

bool sha1BCrypt(std::string_view input, std::array<uint8_t, 20>& digest) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    bool ok = false;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA1_ALGORITHM, nullptr, 0) == 0) {
        if (BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0) {
            if (BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<char*>(input.data())),
                               static_cast<ULONG>(input.size()), 0) == 0 &&
                BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) == 0) {
                ok = true;
            }
            BCryptDestroyHash(hash);
        }
        BCryptCloseAlgorithmProvider(alg, 0);
    }
    return ok;
}

std::string toLowerAscii(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

std::string_view trimAscii(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.remove_suffix(1);
    }
    return s;
}

bool headerContainsToken(std::string_view value, std::string_view token, bool caseInsensitive) {
    const std::string target = caseInsensitive ? toLowerAscii(token) : std::string(token);
    size_t pos = 0;
    while (pos <= value.size()) {
        size_t comma = value.find(',', pos);
        if (comma == std::string_view::npos) comma = value.size();
        std::string_view part = trimAscii(value.substr(pos, comma - pos));
        if (caseInsensitive) {
            if (toLowerAscii(part) == target) return true;
        } else {
            if (part == target) return true;
        }
        if (comma == value.size()) break;
        pos = comma + 1;
    }
    return false;
}

bool sendAll(SOCKET s, const char* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        const int chunk = static_cast<int>(std::min<size_t>(len - sent, 1u << 20));
        const int n = ::send(s, data + sent, chunk, 0);
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

std::string buildServerFrame(uint8_t opcode, std::string_view payload) {
    std::string frame;
    const size_t len = payload.size();
    frame.reserve(10 + len);
    frame.push_back(static_cast<char>(0x80u | (opcode & 0x0Fu)));
    if (len <= 125u) {
        frame.push_back(static_cast<char>(len));
    } else if (len <= 65535u) {
        frame.push_back(static_cast<char>(126));
        frame.push_back(static_cast<char>((len >> 8) & 0xFFu));
        frame.push_back(static_cast<char>(len & 0xFFu));
    } else {
        frame.push_back(static_cast<char>(127));
        const uint64_t len64 = static_cast<uint64_t>(len);
        for (int shift = 56; shift >= 0; shift -= 8) {
            frame.push_back(static_cast<char>((len64 >> shift) & 0xFFu));
        }
    }
    frame.append(payload.data(), payload.size());
    return frame;
}

struct WsConn {
    uint64_t id = 0;
    SOCKET sock = INVALID_SOCKET;
    std::mutex sendMutex;
    std::atomic<bool> closed{false};
    std::atomic<bool> finished{false};
    std::thread thread;

    bool sendFrame(uint8_t opcode, std::string_view payload) {
        std::lock_guard lock(sendMutex);
        if (closed.load() || sock == INVALID_SOCKET) return false;
        const std::string frame = buildServerFrame(opcode, payload);
        return sendAll(sock, frame.data(), frame.size());
    }

    void closeSocket() {
        std::lock_guard lock(sendMutex);
        closed.store(true);
        if (sock != INVALID_SOCKET) {
            ::shutdown(sock, SD_BOTH);
            ::closesocket(sock);
            sock = INVALID_SOCKET;
        }
    }
};

}  // namespace

std::string computeWebSocketAccept(std::string_view clientKey) {
    std::string combined;
    combined.reserve(clientKey.size() + kWsGuid.size());
    combined.append(clientKey);
    combined.append(kWsGuid);
    std::array<uint8_t, 20> digest{};
    if (!sha1BCrypt(combined, digest)) return {};
    return base64Encode(digest.data(), digest.size());
}

struct WebSocketServer::Impl {
    bool wsaStarted = false;
    std::atomic<bool> running{false};
    std::atomic<bool> stopping{false};
    uint16_t port = 0;
    std::string authToken;
    Callbacks cb;

    std::mutex mutex;
    SOCKET listenSock = INVALID_SOCKET;
    uint64_t nextConnId = 1;
    std::map<uint64_t, std::shared_ptr<WsConn>> conns;
    std::vector<std::shared_ptr<WsConn>> finishedConns;
    std::thread acceptThread;

    void joinFinished() {
        std::vector<std::shared_ptr<WsConn>> toJoin;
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

    bool doHandshake(SOCKET s, std::string& leftover) {
        std::string req;
        char buf[2048];
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        size_t headerEnd = std::string::npos;

        while (!stopping.load()) {
            WSAPOLLFD pfd{};
            pfd.fd = s;
            pfd.events = POLLRDNORM;
            const int pr = ::WSAPoll(&pfd, 1, 100);
            if (pr < 0) return false;
            if (pr == 0) {
                if (std::chrono::steady_clock::now() >= deadline) return false;
                continue;
            }
            if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) return false;
            const int n = ::recv(s, buf, static_cast<int>(sizeof(buf)), 0);
            if (n <= 0) return false;
            req.append(buf, static_cast<size_t>(n));
            headerEnd = req.find("\r\n\r\n");
            if (headerEnd != std::string::npos) break;
            if (req.size() > kMaxHandshakeBytes) return false;
        }
        if (headerEnd == std::string::npos) return false;

        leftover = req.substr(headerEnd + 4);
        const std::string_view headerBlock(req.data(), headerEnd);

        // 1 行目 (GET ... HTTP/1.1) を確認
        const size_t firstLineEnd = headerBlock.find("\r\n");
        if (firstLineEnd == std::string_view::npos) return false;
        const std::string_view reqLine = headerBlock.substr(0, firstLineEnd);
        if (!reqLine.starts_with("GET ")) {
            const char resp[] = "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            sendAll(s, resp, sizeof(resp) - 1);
            return false;
        }

        std::map<std::string, std::string> headers;
        size_t pos = firstLineEnd + 2;
        while (pos < headerBlock.size()) {
            size_t lineEnd = headerBlock.find("\r\n", pos);
            if (lineEnd == std::string_view::npos) lineEnd = headerBlock.size();
            const std::string_view line = headerBlock.substr(pos, lineEnd - pos);
            const size_t colon = line.find(':');
            if (colon != std::string_view::npos) {
                std::string key = toLowerAscii(trimAscii(line.substr(0, colon)));
                std::string val(trimAscii(line.substr(colon + 1)));
                auto it = headers.find(key);
                if (it == headers.end()) {
                    headers.emplace(std::move(key), std::move(val));
                } else {
                    it->second += ", " + val;
                }
            }
            if (lineEnd == headerBlock.size()) break;
            pos = lineEnd + 2;
        }

        // 認証トークン検証
        auto authIt = headers.find("x-claude-code-ide-authorization");
        if (authIt == headers.end() || authIt->second != authToken) {
            const char resp[] = "HTTP/1.1 401 Unauthorized\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            sendAll(s, resp, sizeof(resp) - 1);
            return false;
        }

        auto keyIt = headers.find("sec-websocket-key");
        auto upgradeIt = headers.find("upgrade");
        if (keyIt == headers.end() || keyIt->second.empty() ||
            upgradeIt == headers.end() || !headerContainsToken(upgradeIt->second, "websocket", true)) {
            const char resp[] = "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            sendAll(s, resp, sizeof(resp) - 1);
            return false;
        }

        const std::string accept = computeWebSocketAccept(keyIt->second);
        if (accept.empty()) return false;

        std::string resp =
            "HTTP/1.1 101 Switching Protocols\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            "Sec-WebSocket-Accept: " +
            accept + "\r\n";

        auto protoIt = headers.find("sec-websocket-protocol");
        if (protoIt != headers.end() && headerContainsToken(protoIt->second, "mcp", false)) {
            resp += "Sec-WebSocket-Protocol: mcp\r\n";
        }
        resp += "\r\n";

        return sendAll(s, resp.data(), resp.size());
    }

    void handleConnection(std::shared_ptr<WsConn> conn) {
        std::string readBuf;
        bool opened = false;

        if (!stopping.load() && doHandshake(conn->sock, readBuf)) {
            opened = true;
            if (!stopping.load() && cb.onOpen) {
                cb.onOpen(conn->id);
            }

            std::string fragBuf;
            bool inFrag = false;
            auto lastPing = std::chrono::steady_clock::now();
            char tmp[8192];

            auto readExact = [&](size_t needed) -> bool {
                while (readBuf.size() < needed) {
                    if (stopping.load() || conn->closed.load()) return false;
                    WSAPOLLFD pfd{};
                    pfd.fd = conn->sock;
                    pfd.events = POLLRDNORM;
                    const int pr = ::WSAPoll(&pfd, 1, 200);
                    if (pr < 0) return false;
                    if (pr == 0) {
                        const auto now = std::chrono::steady_clock::now();
                        if (now - lastPing >= kPingInterval) {
                            lastPing = now;
                            if (!conn->sendFrame(0x9u, {})) return false;
                        }
                        continue;
                    }
                    if (pfd.revents & (POLLERR | POLLNVAL)) return false;
                    const int n = ::recv(conn->sock, tmp, static_cast<int>(sizeof(tmp)), 0);
                    if (n <= 0) return false;
                    readBuf.append(tmp, static_cast<size_t>(n));
                }
                return true;
            };

            while (!stopping.load() && !conn->closed.load()) {
                if (!readExact(2)) break;
                const uint8_t b0 = static_cast<uint8_t>(readBuf[0]);
                const uint8_t b1 = static_cast<uint8_t>(readBuf[1]);
                const bool fin = (b0 & 0x80u) != 0;
                const uint8_t opcode = static_cast<uint8_t>(b0 & 0x0Fu);
                const bool masked = (b1 & 0x80u) != 0;
                const uint8_t len7 = static_cast<uint8_t>(b1 & 0x7Fu);

                if (!masked) {
                    // クライアントからのフレームはマスク必須 (RFC 6455)
                    const char closeCode[2] = {static_cast<char>(0x03), static_cast<char>(0xEA)};  // 1002
                    conn->sendFrame(0x8u, std::string_view(closeCode, 2));
                    break;
                }

                size_t headerLen = 2;
                uint64_t payloadLen = len7;
                if (len7 == 126u) {
                    if (!readExact(4)) break;
                    payloadLen = (static_cast<uint64_t>(static_cast<uint8_t>(readBuf[2])) << 8) |
                                 static_cast<uint64_t>(static_cast<uint8_t>(readBuf[3]));
                    headerLen = 4;
                } else if (len7 == 127u) {
                    if (!readExact(10)) break;
                    payloadLen = 0;
                    for (int i = 0; i < 8; ++i) {
                        payloadLen = (payloadLen << 8) |
                                     static_cast<uint64_t>(static_cast<uint8_t>(readBuf[2 + i]));
                    }
                    if ((payloadLen & (uint64_t{1} << 63)) != 0) break;
                    headerLen = 10;
                }

                // コントロールフレームの制約確認
                const bool isControl = (opcode >= 0x8u);
                if (isControl && (!fin || payloadLen > 125u)) {
                    const char closeCode[2] = {static_cast<char>(0x03), static_cast<char>(0xEA)};
                    conn->sendFrame(0x8u, std::string_view(closeCode, 2));
                    break;
                }

                if (payloadLen > kMaxMessageBytes) {
                    const char closeCode[2] = {static_cast<char>(0x03), static_cast<char>(0xF1)};  // 1009
                    conn->sendFrame(0x8u, std::string_view(closeCode, 2));
                    break;
                }

                if (!readExact(headerLen + 4)) break;
                uint8_t mask[4];
                for (int i = 0; i < 4; ++i) {
                    mask[i] = static_cast<uint8_t>(readBuf[headerLen + i]);
                }
                readBuf.erase(0, headerLen + 4);

                const size_t plen = static_cast<size_t>(payloadLen);
                if (!readExact(plen)) break;

                std::string payload(readBuf.data(), plen);
                readBuf.erase(0, plen);
                for (size_t i = 0; i < plen; ++i) {
                    payload[i] = static_cast<char>(static_cast<uint8_t>(payload[i]) ^ mask[i & 3u]);
                }

                if (opcode == 0x8u) {
                    // Close
                    conn->sendFrame(0x8u, payload.size() >= 2 ? std::string_view(payload.data(), 2) : std::string_view{});
                    break;
                } else if (opcode == 0x9u) {
                    // Ping -> Pong
                    if (!conn->sendFrame(0xAu, payload)) break;
                } else if (opcode == 0xAu) {
                    // Pong
                } else if (opcode == 0x1u) {
                    // Text
                    if (inFrag) {
                        const char closeCode[2] = {static_cast<char>(0x03), static_cast<char>(0xEA)};
                        conn->sendFrame(0x8u, std::string_view(closeCode, 2));
                        break;
                    }
                    if (fin) {
                        if (!stopping.load() && cb.onMessage) {
                            cb.onMessage(conn->id, payload);
                        }
                    } else {
                        fragBuf = std::move(payload);
                        inFrag = true;
                    }
                } else if (opcode == 0x0u) {
                    // Continuation
                    if (!inFrag) {
                        const char closeCode[2] = {static_cast<char>(0x03), static_cast<char>(0xEA)};
                        conn->sendFrame(0x8u, std::string_view(closeCode, 2));
                        break;
                    }
                    if (fragBuf.size() + payload.size() > kMaxMessageBytes) {
                        const char closeCode[2] = {static_cast<char>(0x03), static_cast<char>(0xF1)};
                        conn->sendFrame(0x8u, std::string_view(closeCode, 2));
                        break;
                    }
                    fragBuf.append(payload);
                    if (fin) {
                        if (!stopping.load() && cb.onMessage) {
                            cb.onMessage(conn->id, fragBuf);
                        }
                        fragBuf.clear();
                        inFrag = false;
                    }
                } else {
                    // 未対応 opcode (Binary 等)
                    const char closeCode[2] = {static_cast<char>(0x03), static_cast<char>(0xEB)};  // 1003
                    conn->sendFrame(0x8u, std::string_view(closeCode, 2));
                    break;
                }
            }
        }

        conn->closeSocket();
        if (opened && !stopping.load() && cb.onClose) {
            cb.onClose(conn->id);
        }
        conn->finished.store(true);
    }

    void acceptLoop() {
        while (!stopping.load()) {
            SOCKET ls = INVALID_SOCKET;
            {
                std::lock_guard lock(mutex);
                ls = listenSock;
            }
            if (ls == INVALID_SOCKET) break;

            sockaddr_in peer{};
            int peerLen = sizeof(peer);
            SOCKET client = ::accept(ls, reinterpret_cast<sockaddr*>(&peer), &peerLen);
            if (client == INVALID_SOCKET) {
                if (stopping.load()) break;
                continue;
            }

            // 終了済み接続スレッドを回収
            joinFinished();

            auto conn = std::make_shared<WsConn>();
            conn->sock = client;
            {
                std::lock_guard lock(mutex);
                if (stopping.load()) {
                    ::closesocket(client);
                    break;
                }
                if (conns.size() >= kMaxConnections) {
                    ::closesocket(client);
                    continue;
                }
                conn->id = nextConnId++;
                conns.emplace(conn->id, conn);
            }
            conn->thread = std::thread([this, conn] { handleConnection(conn); });
        }
    }
};

WebSocketServer::WebSocketServer() : impl_(std::make_unique<Impl>()) {}

WebSocketServer::~WebSocketServer() { stop(); }

bool WebSocketServer::start(std::string authToken, Callbacks cb, std::string* error) {
    stop();

    WSADATA wsa{};
    if (::WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        if (error) *error = "WSAStartup failed";
        return false;
    }
    impl_->wsaStarted = true;

    SOCKET ls = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ls == INVALID_SOCKET) {
        if (error) *error = "socket() failed";
        stop();
        return false;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);  // 127.0.0.1 のみ
    addr.sin_port = 0;                               // OS に空きポートを選ばせる

    if (::bind(ls, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        if (error) *error = "bind(127.0.0.1:0) failed";
        ::closesocket(ls);
        stop();
        return false;
    }

    if (::listen(ls, SOMAXCONN) == SOCKET_ERROR) {
        if (error) *error = "listen() failed";
        ::closesocket(ls);
        stop();
        return false;
    }

    sockaddr_in bound{};
    int boundLen = sizeof(bound);
    if (::getsockname(ls, reinterpret_cast<sockaddr*>(&bound), &boundLen) == SOCKET_ERROR) {
        if (error) *error = "getsockname() failed";
        ::closesocket(ls);
        stop();
        return false;
    }

    impl_->port = ntohs(bound.sin_port);
    impl_->authToken = std::move(authToken);
    impl_->cb = std::move(cb);
    impl_->stopping.store(false);
    impl_->running.store(true);
    {
        std::lock_guard lock(impl_->mutex);
        impl_->listenSock = ls;
    }
    impl_->acceptThread = std::thread([this] { impl_->acceptLoop(); });
    return true;
}

void WebSocketServer::stop() {
    impl_->stopping.store(true);
    impl_->running.store(false);

    SOCKET ls = INVALID_SOCKET;
    std::vector<std::shared_ptr<WsConn>> allConns;
    {
        std::lock_guard lock(impl_->mutex);
        ls = impl_->listenSock;
        impl_->listenSock = INVALID_SOCKET;
        for (auto& [id, c] : impl_->conns) allConns.push_back(c);
        impl_->conns.clear();
        for (auto& c : impl_->finishedConns) allConns.push_back(c);
        impl_->finishedConns.clear();
    }

    if (ls != INVALID_SOCKET) {
        ::closesocket(ls);
    }
    for (auto& c : allConns) {
        c->closeSocket();
    }

    if (impl_->acceptThread.joinable()) {
        impl_->acceptThread.join();
    }
    // acceptThread が抜ける直前に足された接続も回収
    {
        std::lock_guard lock(impl_->mutex);
        for (auto& [id, c] : impl_->conns) {
            c->closeSocket();
            allConns.push_back(c);
        }
        impl_->conns.clear();
        for (auto& c : impl_->finishedConns) allConns.push_back(c);
        impl_->finishedConns.clear();
    }
    for (auto& c : allConns) {
        if (c->thread.joinable()) c->thread.join();
    }

    impl_->port = 0;
    impl_->cb = {};
    if (impl_->wsaStarted) {
        ::WSACleanup();
        impl_->wsaStarted = false;
    }
}

uint16_t WebSocketServer::port() const { return impl_->port; }

bool WebSocketServer::running() const { return impl_->running.load(); }

bool WebSocketServer::sendText(uint64_t connId, std::string_view text) {
    std::shared_ptr<WsConn> conn;
    {
        std::lock_guard lock(impl_->mutex);
        auto it = impl_->conns.find(connId);
        if (it == impl_->conns.end()) return false;
        conn = it->second;
    }
    return conn->sendFrame(0x1u, text);
}

void WebSocketServer::closeConnection(uint64_t connId) {
    std::shared_ptr<WsConn> conn;
    {
        std::lock_guard lock(impl_->mutex);
        auto it = impl_->conns.find(connId);
        if (it == impl_->conns.end()) return;
        conn = it->second;
    }
    conn->closeSocket();
}

}  // namespace mcp
