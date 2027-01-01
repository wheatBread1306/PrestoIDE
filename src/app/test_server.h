// テスト用の窓口 (area-U.md の 9)。CPP_EDITOR_TEST があるときだけ作られる。
// CMake の PRESTO_TEST_HOOKS=OFF (配る exe) では中身ごと入らず、enabled() は常に false
#pragma once
#include <memory>

#include "app/main_window.h"
#include "app/web_view.h"

namespace app {

class TestServer {
public:
    explicit TestServer(MainWindow& w) : w_(w) {}
    ~TestServer();
    static bool enabled();
    bool receive(const COPYDATASTRUCT& data);  // 受け付けたら true

private:
    json::Value run(const json::Value& request);
    json::Value runWeb(const json::Value& request);
    void closeTestWeb();
    json::Value state();
    void reserve(std::function<void()> f);
    void keepFocus();
    void noteFocus();
    void key(const ui::KeyChord& k);
    void type(const std::string& text);

    MainWindow& w_;
    int pending_ = 0;
    HWND focus_ = nullptr;  // 最後に分かっているフォーカス
    std::unique_ptr<WebView> testWeb_;
    Side testWebSide_ = Side::Browser;
    int webScriptSeq_ = 0;
    bool webScriptOk_ = false;
    std::string webScriptResult_;
};

}  // namespace app
