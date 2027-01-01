// プラグインの出力を行に分ける。改行が来ないまま大きくなっても、メモリーを使い切らない
#pragma once
#include <cstddef>
#include <string>
#include <string_view>

namespace app {

// stdout の 1 行は MCP のメッセージ 1 つ。これを超えたらプラグインを止める
inline constexpr size_t kMaxPluginMessage = 64u * 1024 * 1024;
// stderr は記録なので、長い行は切って分ける
inline constexpr size_t kMaxPluginLogLine = 16u * 1024;

struct LineSplitter {
    size_t maxLine = kMaxPluginMessage;
    bool splitLong = false;  // true なら、長い行は maxLine ごとに分けて渡す。false なら overflowed になる
    bool overflowed = false;  // 以後は何も渡さない
    std::string buf;          // 改行の来ていない分 (maxLine 以下)

    template <class Fn>
    void feed(std::string_view chunk, Fn&& onLine) {
        while (!overflowed && !chunk.empty()) {
            const size_t nl = chunk.find('\n');  // 届いた分だけを調べる (長い行で何度も先頭から探さない)
            const std::string_view part = chunk.substr(0, nl);
            if (part.size() > maxLine - buf.size()) {
                if (!splitLong) {
                    overflowed = true;
                    std::string().swap(buf);
                    return;
                }
                const size_t room = maxLine - buf.size();
                buf += part.substr(0, room);
                emit(onLine);
                chunk.remove_prefix(room);
                continue;
            }
            buf += part;
            if (nl == std::string_view::npos) return;
            chunk.remove_prefix(nl + 1);
            emit(onLine);
        }
    }

    template <class Fn>
    void flush(Fn&& onLine) {
        if (!buf.empty()) emit(onLine);
    }

private:
    template <class Fn>
    void emit(Fn&& onLine) {
        std::string_view line(buf);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        onLine(line);
        buf.clear();
    }
};

}  // namespace app
