// Discord Rich Presence (公式 SDK を使わず名前付きパイプで直接 IPC 通信する)
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "core/json.h"

namespace app {

inline constexpr const char* kDiscordClientId = "1582344943844859907";

enum class DiscordMode { Off, App, Details };

DiscordMode parseDiscordMode(std::string_view text);
const char* discordModeName(DiscordMode mode);

// ---- 純粋関数 (単体テスト用。Win32 パイプに触らない) ----

inline constexpr uint32_t kDiscordOpHandshake = 0;
inline constexpr uint32_t kDiscordOpFrame = 1;
inline constexpr uint32_t kDiscordOpClose = 2;
inline constexpr uint32_t kDiscordOpPing = 3;
inline constexpr uint32_t kDiscordOpPong = 4;

struct DiscordFrame {
    uint32_t op = 0;
    std::string payload;
};

enum class DiscordDecodeStatus { Ok, Incomplete, Invalid };

// フレームの組み立て: op (uint32 LE) + 長さ (uint32 LE) + JSON (UTF-8)
std::string encodeDiscordFrame(uint32_t op, std::string_view payload);
// 先頭から 1 フレーム読む。Ok のとき consumed に消費バイト数が入る
DiscordDecodeStatus decodeDiscordFrame(std::string_view buffer, DiscordFrame& out, size_t& consumed);

// 握手用 JSON: {"v":1,"client_id":"1582344943844859907"}
json::Value buildDiscordHandshake(std::string_view clientId = kDiscordClientId);

// モードごとの activity JSON。Off のときは Null
json::Value buildDiscordActivity(DiscordMode mode, std::string_view projectName, std::string_view fileName, int64_t startTimeSec);

// SET_ACTIVITY の JSON (消すときは activity に Null を渡す)
json::Value buildDiscordSetActivity(uint32_t pid, const json::Value& activity, uint64_t nonce);

// このプロセスの開始時刻 (Unix 秒)
int64_t processStartUnixSeconds();

// ---- 裏のスレッドで Discord と話す本体 ----

struct DiscordSnapshot {
    DiscordMode mode = DiscordMode::App;
    bool connected = false;
    json::Value sent;  // 最後に送った activity の JSON (未送信・消去時は Null)
};

class DiscordPresence {
public:
    DiscordPresence();
    ~DiscordPresence();

    DiscordPresence(const DiscordPresence&) = delete;
    DiscordPresence& operator=(const DiscordPresence&) = delete;

    // 起動後 (startServices のあと) に 1 回呼ぶ
    void start(DiscordMode mode, std::string projectName, std::string fileName);

    // UI スレッドから呼ぶ。待たずに裏のスレッドへ渡す
    void update(DiscordMode mode, std::string projectName, std::string fileName);

    // 終了時。つながっていれば activity=null を送って閉じる。待つのは長くても 200ms
    void stop();

    DiscordSnapshot snapshot() const;

private:
    struct Shared;
    std::shared_ptr<Shared> shared_;
    bool started_ = false;
};

}  // namespace app
