// 裏の仕事を 1 本のスレッドで順に行う。結果は core::Post で返すこと
#pragma once
#include <condition_variable>
#include <deque>
#include <exception>
#include <functional>
#include <mutex>
#include <thread>

namespace editor {

class Worker {
public:
    Worker() : thread_([this] { loop(); }) {}
    ~Worker() {  // 始まっている 1 件だけ待ち、残りは捨てる
        {
            std::lock_guard lock(m_);
            stop_ = true;
            jobs_.clear();
        }
        cv_.notify_one();
        thread_.join();
    }
    void add(std::function<void()> job) {
        {
            std::lock_guard lock(m_);
            jobs_.push_back(std::move(job));
        }
        cv_.notify_one();
    }

private:
    void loop() {
        std::unique_lock lock(m_);
        while (true) {
            cv_.wait(lock, [&] { return stop_ || !jobs_.empty(); });
            if (stop_) return;
            auto job = std::move(jobs_.front());
            jobs_.pop_front();
            lock.unlock();
            try {
                job();
            } catch (const std::exception&) {
                // 読めないファイルなど。次の通知でやり直される
            }
            job = nullptr;
            lock.lock();
        }
    }
    std::mutex m_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> jobs_;
    bool stop_ = false;
    std::thread thread_;  // 最後に作る (他のメンバを使うため)
};

}  // namespace editor
