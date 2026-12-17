// ConPTY で 1 つのプログラムを動かす。画面も libvterm も知らない。private (src/terminal の中だけで使う)
#pragma once
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "project/project.h"

namespace terminal {

class Pty {
public:
    // wake: 「受け取れるものがある」の合図。別スレッドから呼ばれる。take() を呼ぶまで 2 回目は来ない。
    //       Pty を破棄した後に呼ばれることもあるので、呼ばれる側は自分の生存を確かめること
    // 失敗したら nullptr。error に UTF-8 の理由 (どの exe が、なぜ)
    static std::unique_ptr<Pty> start(const project::LaunchSpec& spec, int cols, int rows, std::function<void()> wake,
                                      std::string* error = nullptr);
    ~Pty();  // 動いていれば kill() と同じ。待たない

    Pty(const Pty&) = delete;
    Pty& operator=(const Pty&) = delete;

    struct Chunk {
        std::string bytes;   // 最大 max バイト。UTF-8 の途中で切れることがある (libvterm がつなぐ)
        bool more = false;   // まだ残っている。wake は来ないので、呼び出し側が続きを予約する
        bool ended = false;  // プログラムが終わり、出力もすべて渡し終えた。以後ずっと true
        int exitCode = 0;    // ended のときだけ意味がある
    };
    Chunk take(size_t max);

    void write(std::string_view bytes);  // 専用スレッドが書くので、待たされない
    void resize(int cols, int rows);     // 同じ大きさなら何もしない
    void kill();                         // 子孫ごと終了。待たない。この後 take() が ended を返す
    unsigned long pid() const;

private:
    struct Shared;
    explicit Pty(std::shared_ptr<Shared> s);
    std::shared_ptr<Shared> s_;
};

}  // namespace terminal
