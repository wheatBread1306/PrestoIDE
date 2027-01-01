// 伝送路に依存しない MCP (JSON-RPC 2.0) サーバー。
// ツール呼び出しはコンストラクタで受け取った Post 経由で持ち主のスレッドに移す。応答の送信はどのスレッドからでもよい
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "core/json.h"
#include "core/post.h"

namespace mcp {

using ConnectionId = uint64_t;

// 接続の伝送路の種類
enum class TransportKind {
    WebSocket,
    NamedPipe,
    Other,
};

// ツールの応答に含める内容要素
struct ToolContent {
    std::string type = "text";
    std::string text;
};

// ツールの実行結果
struct ToolResult {
    std::vector<ToolContent> content;
    bool isError = false;

    static ToolResult okText(std::string text) {
        return ToolResult{.content = {ToolContent{"text", std::move(text)}}, .isError = false};
    }
    static ToolResult errorText(std::string text) {
        return ToolResult{.content = {ToolContent{"text", std::move(text)}}, .isError = true};
    }
};

// 非同期ツールの応答を返す関数。どのスレッドから呼んでもよく、2 回目以降や切断後の呼び出しは無視する
using Respond = std::function<void(ToolResult)>;

// 登録する MCP ツール定義
struct Tool {
    std::string name;
    std::string description;
    json::Value inputSchema;  // JSON Schema オブジェクト
    std::function<void(const json::Value& args, Respond respond)> call;
    // 呼び出した接続で扱いを変える道具は、call の代わりにこれを入れる
    std::function<void(ConnectionId caller, const json::Value& args, Respond respond)> callFrom;
};

// 接続中のクライアント情報
struct ClientInfo {
    ConnectionId id = 0;
    std::string name;     // initialize の clientInfo.name (未受信なら空)
    std::string version;  // initialize の clientInfo.version
    TransportKind transport = TransportKind::Other;
};

class Server {
public:
    // 1 つの JSON-RPC メッセージ文字列を送る関数。複数スレッドから呼ばれうるため、伝送路側で排他すること
    using Send = std::function<bool(std::string_view message)>;

    explicit Server(core::Post post, std::string serverVersion = "0.1.10");
    ~Server();  // すべての接続を切り、以後は Post されたコールバックを呼ばない

    // ツールを登録する (同名があれば上書き)
    void registerTool(Tool tool);

    // 接続・切断・クライアント名更新を持ち主のスレッドへ知らせるコールバックを設定する
    void setOnClientsChanged(std::function<void()> cb);

    // 接続がまだつながっているか。ID はすべての Server で重ならない。どのスレッドから呼んでもよい
    static bool connected(ConnectionId id);

    // 伝送路から新しい接続を登録する。割り当てた接続 ID を返す
    ConnectionId attach(TransportKind transport, Send send);
    // 接続を解除する。保留中の Respond は以後無視される
    void detach(ConnectionId id);
    // 伝送路から届いた 1 メッセージ分の JSON テキストを処理する (どのスレッドから呼んでもよい)
    void receive(ConnectionId id, std::string_view jsonText);

    // 現在接続中のクライアント一覧を返す
    std::vector<ClientInfo> clients() const;

    // すべての接続に JSON-RPC 2.0 通知を送る (selection_changed など)
    void notifyAll(std::string_view method, json::Value params);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace mcp
