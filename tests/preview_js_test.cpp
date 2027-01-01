// プレビューのページの JavaScript のテスト。Node が無い PC でも ctest で動くように、WebView2 で走らせる
// (WebView2 Runtime が無ければ 77 を返し、ctest は「飛ばした」と出す)。ソースの組み立て (tests/preview/compose_test.js)、
// ページのスクリプトの構文、ページの部品と外を読まないことを確かめる
#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest.h>

#include <windows.h>

#include <objbase.h>
#include <wrl/client.h>
#include <wrl/event.h>

#pragma warning(push, 0)
#include "WebView2.h"
#pragma warning(pop)

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "core/files.h"
#include "core/json.h"
#include "core/text.h"

namespace fs = std::filesystem;
using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

namespace {

fs::path repo() { return fs::path(TEST_DATA_DIR).parent_path().parent_path(); }

std::string read(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    REQUIRE_MESSAGE(in, core::pathUtf8(p));
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

bool contains(const std::string& s, std::string_view needle) { return s.find(needle) != std::string::npos; }

bool pump(const bool& done, DWORD ms = 120000) {
    const ULONGLONG end = GetTickCount64() + ms;
    while (!done && GetTickCount64() < end) {
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 50, QS_ALLINPUT);
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
    return done;
}

// 空のページを 1 つ持つ WebView2
struct Browser {
    HWND hwnd = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPEDWINDOW, 0, 0, 200, 200, nullptr, nullptr, nullptr, nullptr);
    fs::path data = fs::temp_directory_path() / (L"presto_preview_js_" + std::to_wstring(GetCurrentProcessId()));
    ComPtr<ICoreWebView2Controller> controller;
    ComPtr<ICoreWebView2> web;

    bool open() {
        bool done = false;
        const HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
            nullptr, data.c_str(), nullptr,
            Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>([&](HRESULT, ICoreWebView2Environment* env) -> HRESULT {
                if (!env || FAILED(env->CreateCoreWebView2Controller(
                                hwnd, Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                                          [&](HRESULT, ICoreWebView2Controller* c) -> HRESULT {
                                              if (c) {
                                                  controller = c;
                                                  controller->get_CoreWebView2(&web);
                                              }
                                              done = true;
                                              return S_OK;
                                          }).Get())))
                    done = true;
                return S_OK;
            }).Get());
        if (FAILED(hr) || !pump(done) || !web) return false;
        // 表示していないウィンドウでもスクリプトが動くように、空のページを開き終えるまで待つ
        bool loaded = false;
        EventRegistrationToken token{};
        web->add_NavigationCompleted(Callback<ICoreWebView2NavigationCompletedEventHandler>(
                                         [&](ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs*) -> HRESULT {
                                             loaded = true;
                                             return S_OK;
                                         }).Get(),
                                     &token);
        const bool ok = SUCCEEDED(web->NavigateToString(L"<!DOCTYPE html><title>test</title>")) && pump(loaded);
        web->remove_NavigationCompleted(token);
        return ok;
    }

    // 式の値 (JSON の文字列) を返す
    std::string eval(const std::string& script) {
        bool done = false;
        std::string out;
        REQUIRE(SUCCEEDED(web->ExecuteScript(core::toWide(script).c_str(),
                                             Callback<ICoreWebView2ExecuteScriptCompletedHandler>([&](HRESULT, LPCWSTR r) -> HRESULT {
                                                 if (r) out = core::toUtf8(r);
                                                 done = true;
                                                 return S_OK;
                                             }).Get())));
        REQUIRE(pump(done));
        return out;
    }

    ~Browser() {
        if (controller) controller->Close();
        web.Reset();
        controller.Reset();
        DestroyWindow(hwnd);
        std::error_code ec;
        for (int i = 0; i < 30; ++i) {  // ブラウザーのプロセスが終わるまで少し待って消す
            fs::remove_all(data, ec);
            if (!fs::exists(data, ec)) break;
            Sleep(100);
        }
    }
};

Browser* gBrowser = nullptr;

const char* kScripts[] = {"plugins/glsl/preview/compose.js", "plugins/glsl/preview/backend.js", "plugins/glsl/preview/page.js",
                          "plugins/wgsl/preview/compose.js", "plugins/wgsl/preview/backend.js", "plugins/wgsl/preview/page.js",
                          "sdk/preview/shader_player.js"};

}  // namespace

TEST_CASE("プレビューのソースの組み立て (GLSL と WGSL)") {
    const std::string script = read(repo() / "plugins/glsl/preview/compose.js") + "\n;\n" + read(repo() / "plugins/wgsl/preview/compose.js") +
                               "\n;\n" + read(repo() / "tests/preview/compose_test.js");
    const json::Value text = json::parse(gBrowser->eval(script));  // ExecuteScript は文字列を JSON にして返す
    REQUIRE_MESSAGE(text.isString(), "スクリプトが動かなかった");
    const json::Value r = json::parse(text.str());
    for (const auto& f : r["failed"].array) FAIL_CHECK(f.str());
    CHECK(r["cases"].integer() >= 15);
    CHECK(r["checks"].integer() >= 99);
}

TEST_CASE("ページのスクリプトは構文エラーが無い") {
    for (const char* name : kScripts) {
        const std::string code = json::dump(json::Value(read(repo() / name)));
        CHECK_MESSAGE(gBrowser->eval("(function(){try{new Function(" + code + ");return true;}catch(e){return String(e);}})()") == "true", name);
    }
}

TEST_CASE("ページの部品。スクリプトとスタイルは自分のファイルだけ (CSP が埋め込みを許さない)") {
    const std::string player = read(repo() / "sdk/preview/shader_player.js");
    for (const char* lang : {"glsl", "wgsl"}) {
        const std::string html = read(repo() / "plugins" / lang / "preview/index.html");
        for (const char* id : {"notice", "cv", "errors", "errList", "errHint", "msg", "bPlay", "bReset", "status", "name"})
            CHECK_MESSAGE(contains(html, std::string("id=\"") + id + "\""), id);
        CHECK_FALSE(contains(html, "<script>"));
        CHECK_FALSE(contains(html, "<style"));
        CHECK_FALSE(contains(html, "style=\""));
        CHECK_FALSE(contains(html, "http"));
        for (const char* src : {"compose.js", "backend.js", "shader_player.js", "page.js", "shader_player.css"}) CHECK(contains(html, src));
    }
    for (const char* part : {"window.PrestoShader=", "setSource", "iResolution", "iTime", "iMouse", "iFrame"}) CHECK(contains(player, part));
    CHECK_FALSE(contains(player, "innerHTML"));
    const std::string gl = read(repo() / "plugins/glsl/preview/backend.js"), gpu = read(repo() / "plugins/wgsl/preview/backend.js");
    CHECK(contains(gl, "getContext('webgl2'"));
    CHECK_FALSE(contains(gl, "getContext('webgpu')"));
    CHECK(contains(gpu, "navigator.gpu"));
    CHECK(contains(gpu, "getContext('webgpu')"));
    CHECK(contains(gpu, "getCompilationInfo"));
    CHECK_FALSE(contains(gpu, "getContext('webgl2'"));
}

int main(int argc, char** argv) {
    LPWSTR version = nullptr;
    if (FAILED(GetAvailableCoreWebView2BrowserVersionString(nullptr, &version)) || !version) {
        std::puts("WebView2 Runtime が無いので飛ばす");
        return 77;
    }
    CoTaskMemFree(version);
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;
    int result = 1;
    {
        Browser browser;
        if (browser.open()) {
            gBrowser = &browser;
            result = doctest::Context(argc, argv).run();
        } else {
            std::puts("WebView2 を作れません");
        }
    }
    CoUninitialize();
    return result;
}
