// UI スレッドの 1 回だけのタイマー。start し直すと延びる
#pragma once
#include <windows.h>

#include <exception>
#include <functional>
#include <map>
#include <utility>

namespace app {

class Timer {
public:
    explicit Timer(std::function<void()> run) : run_(std::move(run)) {}
    ~Timer() { stop(); }
    Timer(const Timer&) = delete;
    Timer& operator=(const Timer&) = delete;

    void start(UINT ms) {
        stop();
        id_ = SetTimer(nullptr, 0, ms, &Timer::fire);
        if (id_) all()[id_] = this;
    }
    void stop() {
        if (!id_) return;
        KillTimer(nullptr, id_);
        all().erase(std::exchange(id_, 0));
    }
    bool waiting() const { return id_ != 0; }

private:
    static std::map<UINT_PTR, Timer*>& all() {
        static std::map<UINT_PTR, Timer*> timers;
        return timers;
    }
    static void CALLBACK fire(HWND, UINT, UINT_PTR id, DWORD) {
        const auto it = all().find(id);
        if (it == all().end()) {
            KillTimer(nullptr, id);
            return;
        }
        Timer* t = it->second;
        t->stop();
        try {
            t->run_();
        } catch (const std::exception& e) {
            OutputDebugStringA(e.what());
        }
    }

    std::function<void()> run_;
    UINT_PTR id_ = 0;
};

}  // namespace app
