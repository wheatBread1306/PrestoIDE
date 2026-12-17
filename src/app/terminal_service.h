// 内蔵ターミナルを他の機能 (エージェントワークスペースなど) から操作する窓口
#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui/signal.h"

namespace app {

class TerminalService {
public:
    virtual ~TerminalService() = default;

    // 指定の cwd でシェルを起動し、command が空でなければシェル開始後にその行を送って Enter を押す。
    // 戻り値は作成したターミナルの id (失敗時は空文字)
    virtual std::string create(std::string title,
                               const std::filesystem::path& cwd,
                               std::string command = {},
                               std::vector<std::pair<std::string, std::string>> extraEnv = {},
                               bool showAndFocus = true) = 0;

    virtual void activate(const std::string& id, bool focus) = 0;
    virtual void close(const std::string& id) = 0;
    // 貼り付けとして送る。中のプログラムが bracketed paste を使っていればそれで包む。pressEnter が true なら Enter を送る
    virtual bool send(const std::string& id, std::string_view text, bool pressEnter = false) = 0;
    // 前面のターミナルが動いているか / 貼り付けとして送る (Enter は送らない)
    virtual bool activeRunning() const { return false; }
    virtual bool pasteActive(std::string_view) { return false; }

    virtual bool alive(const std::string& id) const = 0;
    virtual uint64_t lastOutputMs(const std::string& id) const = 0;  // GetTickCount64() 基準。無ければ 0
    virtual std::string tailText(const std::string& id, int maxLines = 10) const = 0;

    ui::Signal<std::string> closed;  // id
    ui::Signal<std::string> output;  // id
};

}  // namespace app
