// 要求と応答の対応付け。送る手段は外から渡すので、パイプでもソケットでも、テスト用の偽物でも使える。
// ここは Post を知らない。コールバックは receive() を呼んだスレッドか、時間切れを見張るスレッドから直接呼ぶ
#pragma once
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "core/json.h"

namespace rpc {

enum class Dialect {
    JsonRpc,  // LSP: {"jsonrpc":"2.0","id":1,"method":...,"params":...}
    Dap       // DAP: {"seq":1,"type":"request","command":...,"arguments":...}
};

struct Reply {
    bool ok = false;
    bool timedOut = false;
    json::Value result;  // LSP は result、DAP は body。無ければ Null
    std::string error;   // ok でないときの理由 (UTF-8)
    int errorCode = 0;   // LSP の error.code
};

struct Handlers {
    // LSP の通知 / DAP の event。name は method または event、body は params または body
    std::function<void(const std::string& name, const json::Value& body)> onEvent;
    // 相手からの要求。戻り値を成功の応答として返す。未設定なら LSP は result: null、DAP は success: false を返す
    std::function<json::Value(const std::string& name, const json::Value& body)> onRequest;
    // 区切りか JSON が壊れた。この後 close() と同じ状態になる
    std::function<void(std::string reason)> onBroken;
};

class Channel {
public:
    using Write = std::function<bool(std::string_view bytes)>;  // 待たずに戻ること。複数スレッドから同時には呼ばれない
    using OnReply = std::function<void(Reply)>;

    Channel(Dialect d, Write write, Handlers h);
    ~Channel();  // close() する。戻った後はどのコールバックも呼ばれない (コールバックの中から破棄しないこと)

    // どのスレッドから呼んでもよい。cb は必ず 1 回だけ呼ぶ (応答・時間切れ・書き込み失敗・close)。
    // params が Null なら、LSP の params / DAP の arguments の項目ごと省く。番号 (1 から) を返す
    int64_t request(std::string_view method, json::Value params, std::chrono::milliseconds timeout, OnReply cb);
    void notify(std::string_view method, json::Value params);  // LSP だけ
    void cancel(int64_t id);  // LSP は $/cancelRequest を送る。cb は ok=false ですぐ呼ぶ。終わった番号なら何もしない

    void receive(std::string_view bytes);  // 届いたバイト列。1 つのスレッドから順に呼ぶ
    // 残っている要求をすべて ok=false で終わらせる。以後の request もすぐに失敗を返す。2 回呼んでもよい
    void close(std::string reason);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace rpc
