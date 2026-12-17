// 同じスレッドの中だけの通知。つないだ側はアプリの終わりまで生きている前提なので、解除はない
#pragma once
#include <functional>
#include <utility>
#include <vector>

namespace ui {

template <class... Args>
class Signal {
public:
    void connect(std::function<void(Args...)> f) { slots_.push_back(std::move(f)); }
    void operator()(Args... args) const {
        for (size_t i = 0; i < slots_.size(); ++i) {
            const auto slot = slots_[i];  // 呼び出し中に connect されて vector が動いてもよいように写す
            slot(args...);
        }
    }

private:
    std::vector<std::function<void(Args...)>> slots_;
};

}  // namespace ui
