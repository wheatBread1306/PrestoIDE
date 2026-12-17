// 別スレッドの結果を、持ち主のスレッドへ渡すための約束。
// 非同期 API はすべて Post を受け取り、コールバックは必ず Post 経由 (= 持ち主のスレッド) で呼ぶ。
// オブジェクトを破棄した後にコールバックが走ってはいけない (shared_ptr の alive フラグなどで防ぐ)。
// GUI では PostMessage、probe とテストでは EventQueue が実体になる。
#pragma once
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>

namespace core {

using Task = std::function<void()>;
using Post = std::function<void(Task)>;  // どのスレッドから呼んでもよい

class EventQueue {
public:
    Post poster() {
        return [this](Task t) { push(std::move(t)); };
    }
    void push(Task t) {
        {
            std::lock_guard lock(m_);
            q_.push_back(std::move(t));
        }
        cv_.notify_one();
    }
    // done() が true になるまで処理する。時間切れなら false
    template <class Pred>
    bool runUntil(Pred done, std::chrono::milliseconds timeout) {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (!done()) {
            Task t;
            {
                std::unique_lock lock(m_);
                if (!cv_.wait_until(lock, deadline, [&] { return !q_.empty(); })) return done();
                t = std::move(q_.front());
                q_.pop_front();
            }
            t();
        }
        return true;
    }

private:
    std::mutex m_;
    std::condition_variable cv_;
    std::deque<Task> q_;
};

}  // namespace core
