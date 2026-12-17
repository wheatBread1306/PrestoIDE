// Claude Code 向けの IDE lock ファイル (<port>.lock) の管理。
// 置き場所は %CLAUDE_CONFIG_DIR%\ide、無ければ %USERPROFILE%\.claude\ide。破棄時に自分が作ったファイルだけを削除する
#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace mcp {

// BCryptGenRandom を使って暗号論的に安全な UUID v4 を生成する
std::string generateAuthToken();

// lock ファイルの置き場所ディレクトリを返す (作成はしない)
std::filesystem::path ideLockDirectory();

class IdeLockFile {
public:
    IdeLockFile() = default;
    ~IdeLockFile();  // 自分が書いた lock ファイルを削除する

    IdeLockFile(const IdeLockFile&) = delete;
    IdeLockFile& operator=(const IdeLockFile&) = delete;

    // <port>.lock を作成する。すでに作成済みなら古いものを消してから作り直す
    bool create(uint16_t port, const std::vector<std::filesystem::path>& workspaceFolders,
                std::string authToken, std::string* error = nullptr);

    // 作成済みの lock ファイルの workspaceFolders 一覧を書き換える (worktree 追加時など)
    bool updateFolders(const std::vector<std::filesystem::path>& workspaceFolders,
                       std::string* error = nullptr);

    // 自分が作った lock ファイルを削除する。2 回呼んでもよい
    void remove();

    const std::filesystem::path& path() const { return path_; }
    const std::string& authToken() const { return authToken_; }
    uint16_t port() const { return port_; }
    bool active() const { return !path_.empty(); }

private:
    bool writeLocked(const std::vector<std::filesystem::path>& workspaceFolders, std::string* error);

    std::filesystem::path path_;
    std::string authToken_;
    uint16_t port_ = 0;
};

}  // namespace mcp
