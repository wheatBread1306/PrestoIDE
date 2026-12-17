// Claude Code 向けの最小限の WebSocket サーバー (RFC 6455 / Winsock / 127.0.0.1 限定)。
// コールバックは受信スレッドから直接呼ぶ。stop() または破棄後はコールバックを呼ばない
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace mcp {

// RFC 6455 の Sec-WebSocket-Accept 値を計算する (SHA-1 は BCrypt、Base64 は自作)
std::string computeWebSocketAccept(std::string_view clientKey);

class WebSocketServer {
public:
    struct Callbacks {
        std::function<void(uint64_t connId)> onOpen;
        std::function<void(uint64_t connId, std::string_view text)> onMessage;
        std::function<void(uint64_t connId)> onClose;
    };

    WebSocketServer();
    ~WebSocketServer();  // stop() を呼ぶ。コールバックの中から破棄しないこと

    WebSocketServer(const WebSocketServer&) = delete;
    WebSocketServer& operator=(const WebSocketServer&) = delete;

    // 127.0.0.1 の空きポートで待ち受けを始める。authToken は HTTP Upgrade 時の認証ヘッダーと照合する
    bool start(std::string authToken, Callbacks cb, std::string* error = nullptr);
    // 待ち受けとすべての接続を閉じ、スレッドの終了を待つ。2 回呼んでもよい
    void stop();

    uint16_t port() const;
    bool running() const;

    // テキストフレームを送信する。複数のスレッドから同時に呼んでよい
    bool sendText(uint64_t connId, std::string_view text);
    // 指定した接続を閉じる
    void closeConnection(uint64_t connId);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace mcp
