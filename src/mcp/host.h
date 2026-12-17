// MCP サーバー、WebSocket、名前付きパイプ、Claude Code lock ファイルをまとめて起動・停止する入口
#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "core/post.h"
#include "mcp/server.h"

namespace mcp {

class Host {
public:
    struct StartResult {
        bool ok = false;
        uint16_t port = 0;
        std::string authToken;
        std::string pipeName;
        std::string error;
    };

    explicit Host(core::Post post, std::string serverVersion = "0.1.10");
    ~Host();  // stop() を呼ぶ

    Host(const Host&) = delete;
    Host& operator=(const Host&) = delete;

    // ツール登録や通知に使う MCP サーバー本体
    Server& server();

    // WebSocket、名前付きパイプ (folders が空でないとき)、lock ファイルを起動する
    StartResult start(const std::vector<std::filesystem::path>& folders);
    // lock ファイルの workspaceFolders を更新する
    bool updateFolders(const std::vector<std::filesystem::path>& folders, std::string* error = nullptr);
    // lock ファイルを消し、すべての待ち受けと接続を止める。2 回呼んでもよい
    void stop();

    bool running() const;
    uint16_t port() const;
    const std::string& authToken() const;
    const std::string& pipeName() const;
    const std::filesystem::path& lockFilePath() const;

    // 内蔵ターミナルに渡す環境変数 (CLAUDE_CODE_SSE_PORT, ENABLE_IDE_INTEGRATION, PRESTOIDE_MCP_PIPE)
    std::vector<std::pair<std::string, std::string>> terminalEnv() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace mcp
