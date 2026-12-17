// 実プロジェクトの複製で確かめる重いテスト。環境変数が無ければ飛ばす。
//   CPP_EDITOR_TEST_MASCOT = desktop-mascot の複製 (git clone したもの。元のフォルダは指定しないこと)
//   CPP_EDITOR_TEST_WASM   = wasm-lab の複製
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include <algorithm>
#include <chrono>
#include <fstream>

#include "core/files.h"
#include "core/text.h"
#include "project/project.h"

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using project::State;

namespace {

fs::path envPath(const wchar_t* name) {
    wchar_t buf[1024];
    const DWORD n = GetEnvironmentVariableW(name, buf, 1024);
    if (!n || n >= 1024) {
        MESSAGE("環境変数が無いので飛ばします: " << core::toUtf8(name));
        return {};
    }
    const fs::path p(buf);
    REQUIRE(fs::exists(p / L"CMakeLists.txt"));
    // ユーザーの本物の作業フォルダでは動かさない
    REQUIRE(core::pathKey(p.parent_path()) != core::pathKey(L"S:\\Documents\\Projects"));
    return p;
}

// cmake / ninja / emsdk / node が見つからない環境を作る
void hidePath() {
    wchar_t win[MAX_PATH];
    GetWindowsDirectoryW(win, MAX_PATH);
    const std::wstring w(win);
    SetEnvironmentVariableW(L"PATH", (w + L"\\System32;" + w).c_str());
    for (auto n : {L"EMSDK", L"EMSDK_NODE", L"EMSDK_PYTHON", L"INCLUDE", L"LIB", L"LIBPATH"}) SetEnvironmentVariableW(n, nullptr);
}

struct Opened {
    core::EventQueue q;
    std::string output;
    std::unique_ptr<project::Project> p;
    explicit Opened(const fs::path& path) {
        project::Events ev;
        ev.onState = [](State) {};
        ev.onOutput = [this](project::OutputKind, std::string s) { output += s; };
        p = project::Project::open(path, q.poster(), ev);
    }
    bool ready() {
        q.runUntil([&] { return p->state() == State::Ready || p->state() == State::Failed; }, 300s);
        for (const auto& x : p->problems()) MESSAGE(x.title << " / " << x.detail << " / " << x.fix);
        return p->state() == State::Ready;
    }
    project::BuildResult build(const std::string& t) {
        std::optional<project::BuildResult> r;
        p->build(t, [&](project::BuildResult x) { r = std::move(x); });
        REQUIRE(q.runUntil([&] { return r.has_value(); }, 600s));
        return *r;
    }
    core::RunResult launch(const std::string& t) {
        const auto s = p->launchSpec(t);
        REQUIRE(s);
        core::ProcessOptions o;
        o.exe = s->exe;
        o.args = s->args;
        o.cwd = s->cwd;
        o.env = &s->env;
        return core::run(o, 120000);
    }
};

}  // namespace

TEST_CASE("desktop-mascot: プリセットなし、MSVC") {
    const auto root = envPath(L"CPP_EDITOR_TEST_MASCOT");
    if (root.empty()) return;
    hidePath();
    Opened o(root);
    REQUIRE(o.ready());
    REQUIRE(o.p->targets().size() == 2);
    const auto r = o.build("");
    INFO(o.output);
    CHECK(r.ok);
    CHECK(std::none_of(r.diagnostics.begin(), r.diagnostics.end(), [](const auto& d) { return d.severity == project::Severity::Error; }));
    const auto s = o.p->launchSpec("JollyOnDesk");  // 画面が出るので起動はしない
    REQUIRE(s);
    CHECK(fs::exists(s->exe));
    // 本体は exe のフォルダから 5 階層まで遡って assets\mascot.json と notification.wav を探す
    for (const auto* rel : {L"assets\\mascot.json", L"notification.wav"}) {
        bool found = false;
        fs::path d = s->exe.parent_path();
        for (int i = 0; i < 5 && !found; ++i, d = d.parent_path()) found = fs::exists(d / rel);
        CHECK_MESSAGE(found, core::toUtf8(rel));
    }
}

TEST_CASE("wasm-lab: プリセットあり、Emscripten、PATH に何もない") {
    const auto root = envPath(L"CPP_EDITOR_TEST_WASM");
    if (root.empty()) return;
    hidePath();
    Opened o(root);
    REQUIRE(o.ready());
    REQUIRE(o.p->configs().size() == 2);
    CHECK(o.p->configs()[0].id == "wasm-debug");
    CHECK(o.p->configs()[0].toolchain == project::Toolchain::Emscripten);
    CHECK(o.p->configs()[1].release);
    const auto& ts = o.p->targets();
    auto runnable = [&](const char* n) {
        return std::any_of(ts.begin(), ts.end(), [&](const auto& t) { return t.name == n && t.runnable; });
    };
    for (auto n : {"app", "blackhole", "bh_test", "run-node", "serve", "serve-blackhole", "bh-test"}) CHECK_MESSAGE(runnable(n), n);
    CHECK(!runnable("bh_core"));
    CHECK(o.build("").ok);
    INFO(o.output);
    const auto appSpec = o.p->launchSpec("app");
    REQUIRE(appSpec);
    CHECK(appSpec->html.filename() == L"app.html");  // .html はブラウザで開く
    CHECK(appSpec->exe.empty());
    CHECK(o.launch("run-node").out.find("add(2, 3) = 5") != std::string::npos);
    CHECK(o.launch("bh_test").out.find("all tests passed") != std::string::npos);  // .js は node
    CHECK(!core::findOnPath(o.p->environment(), L"em++.exe").empty());
}

TEST_CASE("clang-cl: PATH に何もない環境から検出して構成とビルド") {
    const fs::path work = fs::temp_directory_path() / (L"cpp-editor-clang-" + std::to_wstring(GetCurrentProcessId()));
    fs::remove_all(work);
    const fs::path root = work / L"proj";
    fs::create_directories(root);
    {
        std::ofstream(root / L"CMakeLists.txt", std::ios::binary)
            << "cmake_minimum_required(VERSION 3.20)\nproject(clangcheck LANGUAGES CXX)\n"
               "set(CMAKE_CXX_STANDARD 20)\nadd_compile_options(/utf-8 /W4)\nadd_executable(app main.cpp)\n";
        std::ofstream(root / L"main.cpp", std::ios::binary)
            << "#include <cstdio>\nint main() { std::puts(\"clang-ok\"); return 0; }\n";
    }

    const auto envBefore = core::currentEnvironment();
    const auto restore = [&] {
        for (const auto* n : {L"PATH", L"CPP_EDITOR_DATA", L"EMSDK", L"EMSDK_NODE", L"EMSDK_PYTHON", L"INCLUDE", L"LIB", L"LIBPATH"}) {
            const auto it = envBefore.find(n);
            SetEnvironmentVariableW(n, it == envBefore.end() ? nullptr : it->second.c_str());
        }
    };
    hidePath();
    SetEnvironmentVariableW(L"CPP_EDITOR_DATA", (work / L"data").c_str());

    Opened o(root);
    const bool ok = o.ready();
    if (!ok) {
        restore();
        MESSAGE("MSVC が無いので飛ばします");
        return;
    }
    const auto& cfgs = o.p->configs();
    CHECK((cfgs.size() == 3 || cfgs.size() == 6));
    const bool hasClang = std::any_of(cfgs.begin(), cfgs.end(), [](const project::Config& c) { return c.id == "clang-debug"; });
    if (hasClang) {
        CHECK(cfgs.size() == 6);
        o.p->setActiveConfig("clang-debug");
        REQUIRE(o.q.runUntil([&] { return o.p->state() == State::Ready && o.p->activeConfig()->id == "clang-debug"; }, 300s));
        const auto r = o.build("app");
        INFO(o.output);
        CHECK(r.ok);
        CHECK(o.launch("app").out.find("clang-ok") != std::string::npos);
        const auto s = o.p->launchSpec("app");
        REQUIRE(s);
        CHECK(fs::exists(s->exe.parent_path() / L"app.pdb"));
    } else {
        MESSAGE("clang-cl が無いので飛ばします");
    }
    restore();
}
