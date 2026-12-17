// プラグインのウィンドウをタブに埋め込む ui::Widget。応答監視 (ハング検知) と終了時の再起動 UI を持つ
#pragma once
#include <windows.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "core/json.h"
#include "core/post.h"
#include "ui/widget.h"

namespace app {

class PluginTab final : public ui::Widget {
public:
    enum class State { Starting, Attached, Unresponsive, Exited };

    PluginTab(HWND parent, core::Post post, std::string title);
    ~PluginTab() override;

    // プラグインの最上位ウィンドウを埋め込む。検証失敗時は false で error に理由
    bool attach(HWND child, DWORD expectedPid, std::string* error = nullptr);
    void detach();
    void setStarting();
    void setExited(int exitCode);

    State state() const { return state_; }
    HWND embeddedHwnd() const { return embedded_; }
    HWND hostHwnd() const { return hostHwnd_; }
    int exitCode() const { return exitCode_; }

    // テストからボタンを押す口 ("stop" / "wait" / "restart")
    bool press(std::string_view buttonId);
    json::Value testState() const;

    std::function<void()> onStop;
    std::function<void()> onRestart;

protected:
    void paint(ui::Canvas& c) override;
    void layout() override;
    void mouse(const ui::MouseEvent& e) override;
    void onTimer(UINT_PTR id) override;
    HCURSOR cursor(float x, float y) override;

private:
    struct Button {
        std::string id;
        std::string label;
        ui::Rect rect;
        bool primary = false;
    };

    static constexpr UINT_PTR kWatchdogTimer = 1;

    void syncChildBounds();
    void startProbe();
    void rebuildButtons();
    const Button* hitButton(float x, float y) const;

    core::Post post_;
    std::shared_ptr<bool> alive_;
    std::string title_;
    HWND hostHwnd_ = nullptr;
    HWND embedded_ = nullptr;
    LONG_PTR savedStyle_ = 0;
    LONG_PTR savedExStyle_ = 0;
    State state_ = State::Starting;
    int exitCode_ = 0;
    int consecutiveMisses_ = 0;
    bool probeInFlight_ = false;
    bool waiting_ = false;
    std::vector<Button> buttons_;
    std::string hovered_;
};

}  // namespace app
