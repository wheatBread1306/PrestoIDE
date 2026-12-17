#include "app/plugin_tab.h"

#include <algorithm>
#include <thread>

#include "core/i18n.h"
#include "ui/theme.h"

namespace app {

namespace theme = ui::theme;

namespace {

constexpr LONG_PTR kStripStyles =
    WS_POPUP | WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU | WS_BORDER | WS_DLGFRAME;
constexpr LONG_PTR kStripExStyles = WS_EX_APPWINDOW | WS_EX_WINDOWEDGE | WS_EX_DLGMODALFRAME | WS_EX_CLIENTEDGE;

const char* stateName(PluginTab::State s) {
    switch (s) {
        case PluginTab::State::Starting: return "starting";
        case PluginTab::State::Attached: return "attached";
        case PluginTab::State::Unresponsive: return "unresponsive";
        case PluginTab::State::Exited: return "exited";
    }
    return "starting";
}

}  // namespace

PluginTab::PluginTab(HWND parent, core::Post post, std::string title)
    : ui::Widget(parent, {.focusable = true}),
      post_(std::move(post)),
      alive_(std::make_shared<bool>(true)),
      title_(std::move(title)) {
    hostHwnd_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, 0, 0, hwnd(), nullptr,
                                GetModuleHandleW(nullptr), nullptr);
    rebuildButtons();
}

PluginTab::~PluginTab() {
    *alive_ = false;
    stopTimer(kWatchdogTimer);
    detach();
    if (hostHwnd_ && IsWindow(hostHwnd_)) {
        DestroyWindow(hostHwnd_);
        hostHwnd_ = nullptr;
    }
}

bool PluginTab::attach(HWND child, DWORD expectedPid, std::string* error) {
    if (!child || !IsWindow(child)) {
        if (error) *error = "Invalid window handle";
        return false;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(child, &pid);
    if (pid == 0 || pid != expectedPid) {
        if (error) *error = "Window does not belong to this plugin process";
        return false;
    }
    const LONG_PTR style = GetWindowLongPtrW(child, GWL_STYLE);
    if (GetParent(child) != nullptr || (style & WS_CHILD) != 0) {
        if (error) *error = "Window must be a top-level window";
        return false;
    }

    if (embedded_ && embedded_ != child) detach();

    savedStyle_ = style;
    savedExStyle_ = GetWindowLongPtrW(child, GWL_EXSTYLE);

    const LONG_PTR newStyle = (style & ~kStripStyles) | WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS;
    const LONG_PTR newExStyle = savedExStyle_ & ~kStripExStyles;
    SetWindowLongPtrW(child, GWL_STYLE, newStyle);
    SetWindowLongPtrW(child, GWL_EXSTYLE, newExStyle);

    if (!SetParent(child, hostHwnd_)) {
        SetWindowLongPtrW(child, GWL_STYLE, savedStyle_);
        SetWindowLongPtrW(child, GWL_EXSTYLE, savedExStyle_);
        if (error) *error = "SetParent failed";
        return false;
    }

    embedded_ = child;
    state_ = State::Attached;
    consecutiveMisses_ = 0;
    waiting_ = false;
    probeInFlight_ = false;

    syncChildBounds();
    ShowWindow(hostHwnd_, SW_SHOW);
    SetWindowPos(child, nullptr, 0, 0, 0, 0,
                 SWP_ASYNCWINDOWPOS | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    syncChildBounds();

    startTimer(kWatchdogTimer, 1000);
    rebuildButtons();
    invalidate();
    return true;
}

void PluginTab::detach() {
    stopTimer(kWatchdogTimer);
    if (hostHwnd_ && IsWindow(hostHwnd_)) {
        ShowWindow(hostHwnd_, SW_HIDE);
    }
    HWND target = embedded_;
    const bool wasHung = (state_ == State::Unresponsive);
    embedded_ = nullptr;
    consecutiveMisses_ = 0;
    waiting_ = false;

    if (target && IsWindow(target)) {
        if (wasHung) {
            // 応答がない相手へ同期 API を呼ぶと UI スレッドが止まるので裏スレッドで外す
            std::thread([target] {
                if (IsWindow(target)) {
                    ShowWindowAsync(target, SW_HIDE);
                    SetParent(target, nullptr);
                }
            }).detach();
        } else {
            ShowWindowAsync(target, SW_HIDE);
            SetParent(target, nullptr);
            if (savedStyle_ != 0) {
                SetWindowLongPtrW(target, GWL_STYLE, savedStyle_ & ~WS_VISIBLE);
                SetWindowLongPtrW(target, GWL_EXSTYLE, savedExStyle_);
            }
        }
    }
    savedStyle_ = 0;
    savedExStyle_ = 0;
}

void PluginTab::setStarting() {
    detach();
    state_ = State::Starting;
    rebuildButtons();
    invalidate();
}

void PluginTab::setExited(int exitCode) {
    stopTimer(kWatchdogTimer);
    if (hostHwnd_ && IsWindow(hostHwnd_)) ShowWindow(hostHwnd_, SW_HIDE);
    embedded_ = nullptr;
    consecutiveMisses_ = 0;
    waiting_ = false;
    probeInFlight_ = false;
    exitCode_ = exitCode;
    state_ = State::Exited;
    rebuildButtons();
    invalidate();
}

void PluginTab::syncChildBounds() {
    if (!hostHwnd_ || !IsWindow(hostHwnd_)) return;
    RECT rc{};
    GetClientRect(hwnd(), &rc);
    const int w = std::max<int>(0, rc.right - rc.left);
    const int h = std::max<int>(0, rc.bottom - rc.top);
    MoveWindow(hostHwnd_, 0, 0, w, h, FALSE);
    if (state_ == State::Attached && embedded_ && IsWindow(embedded_)) {
        SetWindowPos(embedded_, nullptr, 0, 0, w, h, SWP_ASYNCWINDOWPOS | SWP_NOACTIVATE | SWP_NOZORDER);
    }
}

void PluginTab::layout() {
    syncChildBounds();
    rebuildButtons();
}

void PluginTab::onTimer(UINT_PTR id) {
    if (id != kWatchdogTimer) return;
    if ((state_ == State::Attached || (state_ == State::Unresponsive && waiting_)) && embedded_) {
        startProbe();
    }
}

void PluginTab::startProbe() {
    if (probeInFlight_ || !embedded_) return;
    HWND target = embedded_;
    if (!IsWindow(target)) return;
    probeInFlight_ = true;
    auto alive = alive_;
    auto post = post_;
    std::thread([this, alive, post, target] {
        DWORD_PTR res = 0;
        const LRESULT ok = SendMessageTimeoutW(target, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, 500, &res);
        post([this, alive, target, responsive = (ok != 0)] {
            if (!*alive) return;
            probeInFlight_ = false;
            if (embedded_ != target) return;

            if (responsive) {
                consecutiveMisses_ = 0;
                if (state_ == State::Unresponsive && waiting_) {
                    if (IsWindow(target)) {
                        if (GetParent(target) != hostHwnd_) {
                            const LONG_PTR style = GetWindowLongPtrW(target, GWL_STYLE);
                            SetWindowLongPtrW(target, GWL_STYLE, (style & ~kStripStyles) | WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS);
                            SetParent(target, hostHwnd_);
                        }
                        state_ = State::Attached;
                        waiting_ = false;
                        syncChildBounds();
                        ShowWindow(hostHwnd_, SW_SHOW);
                        SetWindowPos(target, nullptr, 0, 0, 0, 0,
                                     SWP_ASYNCWINDOWPOS | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
                        rebuildButtons();
                        invalidate();
                    }
                }
                return;
            }

            if (state_ == State::Attached) {
                ++consecutiveMisses_;
                if (consecutiveMisses_ >= 2) {
                    // 自分の子入れ物だけ即座に隠す (同一スレッドなので絶対に待たない)
                    if (hostHwnd_ && IsWindow(hostHwnd_)) ShowWindow(hostHwnd_, SW_HIDE);
                    state_ = State::Unresponsive;
                    waiting_ = false;
                    // 相手ウィンドウの切り離しは裏スレッドで試みる
                    std::thread([target] {
                        if (IsWindow(target)) {
                            ShowWindowAsync(target, SW_HIDE);
                            SetParent(target, nullptr);
                        }
                    }).detach();
                    rebuildButtons();
                    invalidate();
                }
            }
        });
    }).detach();
}

void PluginTab::rebuildButtons() {
    buttons_.clear();
    const ui::Rect r = client();
    const float cx = r.w * 0.5f;
    const float btnY = r.h * 0.5f + 16.0f;
    const float btnH = 28.0f;

    if (state_ == State::Unresponsive) {
        const float w1 = 100.0f;
        const float w2 = 100.0f;
        const float gap = 12.0f;
        const float total = w1 + gap + w2;
        const float x0 = cx - total * 0.5f;
        buttons_.push_back({"stop", core::tr("止める"), {x0, btnY, w1, btnH}, true});
        buttons_.push_back({"wait", core::tr("待つ"), {x0 + w1 + gap, btnY, w2, btnH}, false});
    } else if (state_ == State::Exited) {
        const float w1 = 110.0f;
        buttons_.push_back({"restart", core::tr("再起動"), {cx - w1 * 0.5f, btnY, w1, btnH}, true});
    }
}

const PluginTab::Button* PluginTab::hitButton(float x, float y) const {
    for (const auto& b : buttons_) {
        if (x >= b.rect.x && x <= b.rect.x + b.rect.w && y >= b.rect.y && y <= b.rect.y + b.rect.h) return &b;
    }
    return nullptr;
}

void PluginTab::paint(ui::Canvas& c) {
    const ui::Rect r = client();
    c.fill(r, theme::editorBg);
    if (state_ == State::Attached) return;

    std::string heading;
    std::string sub;
    if (state_ == State::Starting) {
        heading = core::trf("{} を起動しています…", title_);
    } else if (state_ == State::Unresponsive) {
        heading = core::tr("応答していません");
        sub = waiting_ ? core::tr("応答を待っています…")
                       : core::tr("プラグインが応答しなくなったため、本体を守るために切り離しました");
    } else if (state_ == State::Exited) {
        heading = core::trf("プラグインが終了しました (終了コード {})", exitCode_);
    }

    const float textY = r.h * 0.5f - 36.0f;
    c.text(heading, {16.0f, textY, std::max(0.0f, r.w - 32.0f), 24.0f}, theme::text, ui::Font::Title, ui::Align::Center);
    if (!sub.empty()) {
        c.text(sub, {16.0f, textY + 26.0f, std::max(0.0f, r.w - 32.0f), 20.0f}, theme::textDim, ui::Font::Ui, ui::Align::Center);
    }

    for (const auto& b : buttons_) {
        const bool hov = (hovered_ == b.id);
        const ui::Color bg = b.primary ? (hov ? theme::link : theme::accent) : (hov ? theme::hover : theme::panelBg);
        c.fill(b.rect, bg, 4.0f);
        if (!b.primary) c.frame(b.rect, theme::border, 4.0f);
        c.text(b.label, b.rect, theme::text, ui::Font::Ui, ui::Align::Center);
    }
}

void PluginTab::mouse(const ui::MouseEvent& e) {
    if (e.kind == ui::MouseEvent::Kind::Move) {
        const Button* b = hitButton(e.x, e.y);
        const std::string id = b ? b->id : std::string();
        if (id != hovered_) {
            hovered_ = id;
            invalidate();
        }
        return;
    }
    if (e.kind == ui::MouseEvent::Kind::Leave) {
        if (!hovered_.empty()) {
            hovered_.clear();
            invalidate();
        }
        return;
    }
    if (e.kind == ui::MouseEvent::Kind::Up && e.button == ui::MouseEvent::Button::Left) {
        if (const Button* b = hitButton(e.x, e.y)) {
            press(b->id);
        }
    }
}

HCURSOR PluginTab::cursor(float x, float y) {
    return hitButton(x, y) ? LoadCursorW(nullptr, IDC_HAND) : nullptr;
}

bool PluginTab::press(std::string_view buttonId) {
    if (buttonId == "stop" && state_ == State::Unresponsive) {
        if (onStop) onStop();
        return true;
    }
    if (buttonId == "wait" && state_ == State::Unresponsive) {
        waiting_ = true;
        consecutiveMisses_ = 0;
        invalidate();
        startProbe();
        return true;
    }
    if (buttonId == "restart" && state_ == State::Exited) {
        if (onRestart) onRestart();
        return true;
    }
    return false;
}

json::Value PluginTab::testState() const {
    auto o = json::Value::makeObject();
    o.set("state", stateName(state_))
        .set("exitCode", exitCode_)
        .set("waiting", waiting_)
        .set("embeddedHwnd", static_cast<long long>(reinterpret_cast<uintptr_t>(embedded_)))
        .set("hostHwnd", static_cast<long long>(reinterpret_cast<uintptr_t>(hostHwnd_)))
        .set("tabHwnd", static_cast<long long>(reinterpret_cast<uintptr_t>(hwnd())))
        .set("visible", visible());
    auto btns = json::Value::makeArray();
    for (const auto& b : buttons_) btns.push(b.id);
    o.set("buttons", std::move(btns));
    return o;
}

}  // namespace app
