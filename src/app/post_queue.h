// core::Post の実体。どのスレッドからでも積め、UI スレッドで順に実行する (area-U.md の 2)
#pragma once
#include <windows.h>

#include <memory>

#include "core/post.h"

namespace app {

class PostQueue {
public:
    PostQueue();
    ~PostQueue();
    PostQueue(const PostQueue&) = delete;
    PostQueue& operator=(const PostQueue&) = delete;

    core::Post poster() const;
    void close();  // 残りと、これから積まれる分を捨てる

    // 外側のメッセージループ。WM_QUIT まで戻らない。process には、この待ち行列のもの以外が渡る。
    // 積まれた仕事より、届いているキーや描画を先に通す。GetMessage に任せると、Post されたものが必ず先に来て入力が止まるため
    template <class F>
    int run(F process) {
        ULONGLONG waitingSince = 0;  // 0 なら仕事はない
        for (MSG m;;) {
            if (!PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
                if (waitingSince) {
                    waitingSince = 0;
                    drain();
                } else {
                    WaitMessage();
                }
                continue;
            }
            if (m.message == WM_QUIT) return static_cast<int>(m.wParam);
            if (isDrain(m)) {
                if (!waitingSince) waitingSince = GetTickCount64() | 1;
            } else {
                process(m);
            }
            if (waitingSince && GetTickCount64() - waitingSince > 15) {
                waitingSince = 0;
                drain();
            }
        }
    }

private:
    struct State;
    static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l);
    bool isDrain(const MSG& m) const;
    void drain();
    std::shared_ptr<State> state_;
};

}  // namespace app
