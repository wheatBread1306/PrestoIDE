#include "app/post_queue.h"

#include <exception>

namespace app {

namespace {
constexpr UINT kDrain = WM_APP + 1;
constexpr double kBudgetMs = 8;
}  // namespace

struct PostQueue::State {
    std::mutex m;
    std::deque<core::Task> tasks;
    HWND hwnd = nullptr;
    bool posted = false;  // kDrain が届く途中
    bool closed = false;

    void push(core::Task t) {
        std::lock_guard lock(m);
        if (closed) return;
        tasks.push_back(std::move(t));
        request();
    }
    void request() {  // m を持って呼ぶ
        if (!posted) posted = PostMessageW(hwnd, kDrain, 0, 0) != FALSE;
    }
};

PostQueue::PostQueue() : state_(std::make_shared<State>()) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"CppEditorPost";
    RegisterClassW(&wc);
    state_->hwnd = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
    SetWindowLongPtrW(state_->hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
}

PostQueue::~PostQueue() {
    close();
    SetWindowLongPtrW(state_->hwnd, GWLP_USERDATA, 0);
    DestroyWindow(state_->hwnd);
}

core::Post PostQueue::poster() const {
    return [s = state_](core::Task t) { s->push(std::move(t)); };
}

void PostQueue::close() {
    std::deque<core::Task> rest;  // 鍵の外で破棄する
    std::lock_guard lock(state_->m);
    state_->closed = true;
    rest.swap(state_->tasks);
}

bool PostQueue::isDrain(const MSG& m) const { return m.hwnd == state_->hwnd && m.message == kDrain; }

void PostQueue::drain() {
    const auto s = state_;
    LARGE_INTEGER frequency, start, now;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&start);
    {
        std::lock_guard lock(s->m);
        s->posted = false;
    }
    while (true) {
        core::Task t;
        {
            std::lock_guard lock(s->m);
            if (s->tasks.empty()) return;
            t = std::move(s->tasks.front());
            s->tasks.pop_front();
            // この仕事が確認のウィンドウなどで中のループを回しても、続きが届くようにしておく
            if (!s->tasks.empty()) s->request();
        }
        try {
            t();
        } catch (const std::exception& e) {
            OutputDebugStringA("Post の仕事で例外: ");
            OutputDebugStringA(e.what());
            OutputDebugStringA("\n");
        }
        QueryPerformanceCounter(&now);
        if (static_cast<double>(now.QuadPart - start.QuadPart) * 1000 / static_cast<double>(frequency.QuadPart) > kBudgetMs) return;
    }
}

// ここに来るのは、外側のループではなく、確認のウィンドウやウィンドウのドラッグなどの中のループが配ったとき
LRESULT CALLBACK PostQueue::proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    auto* self = reinterpret_cast<PostQueue*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    if (self && m == kDrain) {
        // すぐ実行せずタイマー (入力や描画より後) に回し、入力を先に通す
        SetTimer(h, 1, USER_TIMER_MINIMUM, nullptr);
        return 0;
    }
    if (self && m == WM_TIMER) {
        KillTimer(h, 1);
        self->drain();
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

}  // namespace app
