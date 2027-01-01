// 名前付きパイプのサーバー (stdio 橋渡しクライアント用、1 行 1 JSON メッセージ)。
// 現在のユーザーだけがつなげるセキュリティ記述子と PIPE_REJECT_REMOTE_CLIENTS を付ける
#pragma once
#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace mcp {

// フォルダの絶対パスを正規化し、FNV-1a 64 ビットの 16 進 16 桁を使ったパイプ名を返す
// 形式: \\.\pipe\PrestoIDE-mcp-<16桁の16進数>
std::string pipeNameForFolder(const std::filesystem::path& folder);

// パイプの名前は推測できるので、別のアカウントや低整合性のプロセスが先に作れる。
// 持ち主が自分 (昇格した PrestoIDE が作ると Administrators) で、整合性が中以上のときだけ true。調べられなければ false
bool isTrustedPipe(HANDLE pipe);

// 1 メッセージ (1 行) の上限。超えた接続は切る。大きいファイルの差分が通る大きさにする
inline constexpr size_t kMaxLineBytes = 64u * 1024u * 1024u;

class PipeServer {
public:
    struct Callbacks {
        std::function<void(uint64_t connId)> onOpen;
        std::function<void(uint64_t connId, std::string_view line)> onMessage;
        std::function<void(uint64_t connId)> onClose;
    };

    PipeServer();
    ~PipeServer();  // stop() を呼ぶ。コールバックの中から破棄しないこと

    PipeServer(const PipeServer&) = delete;
    PipeServer& operator=(const PipeServer&) = delete;

    // 指定したパイプ名で待ち受けを始める。戻った時点で最初のパイプが開いており、すぐ接続できる
    bool start(std::string pipeName, Callbacks cb, std::string* error = nullptr);
    // 待ち受けとすべての接続を閉じ、スレッドの終了を待つ。2 回呼んでもよい
    void stop();

    const std::string& pipeName() const;
    bool running() const;

    // 1 行の JSON メッセージを送る (末尾に '\n' を付ける)。複数スレッドから同時に呼んでよい
    bool sendLine(uint64_t connId, std::string_view line);
    // 指定した接続を閉じる
    void closeConnection(uint64_t connId);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace mcp
