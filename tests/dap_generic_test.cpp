// GenericSession + vscode-js-debug の実機テスト
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>
#include <tlhelp32.h>

#include <algorithm>
#include <chrono>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <thread>

#include "core/files.h"
#include "core/json.h"
#include "core/process.h"
#include "core/text.h"
#include "dap/generic_session.h"
#include "data/protocol/support.h"

using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

fs::path jsDebugServer() {
    return (fs::path(TEST_DATA_DIR).parent_path().parent_path() / L"tools" / L"js-debug" / L"src" / L"dapDebugServer.js")
        .lexically_normal();
}

int countChildNodeProcesses() {
    const DWORD self = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    int count = 0;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        if (pe.th32ParentProcessID == self && _wcsicmp(pe.szExeFile, L"node.exe") == 0) ++count;
    }
    CloseHandle(snap);
    return count;
}

const dap::Variable& named(const std::vector<dap::Variable>& list, std::string_view name) {
    const auto it = std::find_if(list.begin(), list.end(), [&](const auto& v) { return v.name == name; });
    INFO("変数名: ", std::string(name));
    REQUIRE(it != list.end());
    return *it;
}

}  // namespace

TEST_CASE("GenericSession: 大きすぎるメッセージは、理由を付けて終わる") {
    dap::GenericOptions opts;
    opts.exe = core::findOnPath(core::currentEnvironment(), L"cmd.exe");
    // 偽のアダプター。つながりができるのを少し待ってから、大きすぎる長さを送る
    opts.args = {L"/d", L"/c", L"ping -n 2 127.0.0.1 >nul&echo Content-Length: 900000000&echo.&ping -n 20 127.0.0.1 >nul"};
    opts.name = "fake";
    std::mutex m;
    std::deque<core::Task> tasks;
    std::optional<std::string> ended;
    dap::Events e;
    e.onEnded = [&](int, std::string error) { ended = std::move(error); };
    dap::GenericSession session(opts, {}, [&](core::Task t) {
        std::lock_guard lock(m);
        tasks.push_back(std::move(t));
    }, std::move(e));
    for (int i = 0; i < 1000 && !ended; ++i) {
        std::this_thread::sleep_for(10ms);
        std::deque<core::Task> now;
        {
            std::lock_guard lock(m);
            now.swap(tasks);
        }
        for (auto& t : now) t();
    }
    REQUIRE(ended);
    CHECK(ended->find("64 MB") != std::string::npos);
}

TEST_CASE("GenericSession: vscode-js-debug で停止・変数・再開・終了") {
    const fs::path node = core::findOnPath(core::currentEnvironment(), L"node.exe");
    if (node.empty()) {
        MESSAGE("node が PATH に無いので飛ばします");
        return;
    }
    const fs::path server = jsDebugServer();
    if (!fs::exists(server)) {
        MESSAGE("tools/js-debug/src/dapDebugServer.js が無いので飛ばします");
        return;
    }

    const int port = dap::freeTcpPort();
    REQUIRE(port > 0);

    const fs::path dir = support::workDir(L"dap_generic");
    const fs::path appJs = (dir / L"app.js").lexically_normal().make_preferred();
    {
        std::ofstream f(appJs, std::ios::binary);
        f << "let total = 0;\n"
             "for (let i = 1; i <= 3; i++) {\n"
             "  total += i;\n"
             "}\n"
             "console.log(\"total\", total);\n";
    }

    dap::GenericOptions opts;
    opts.exe = node;
    opts.args = {server.wstring(), std::to_wstring(port), L"127.0.0.1"};
    opts.cwd = dir;
    opts.tcp = true;
    opts.port = port;
    opts.adapterId = "pwa-node";
    opts.name = "JavaScript デバッガー";
    opts.launch = json::Value::makeObject();
    opts.launch.set("type", "pwa-node")
        .set("request", "launch")
        .set("name", "t")
        .set("program", core::pathUtf8(appJs))
        .set("cwd", core::pathUtf8(dir));

    core::EventQueue queue;
    std::vector<dap::Stopped> stops;
    size_t seen = 0;
    std::string out, console;
    int ended = 0;
    int bpUpdates = 0;
    std::string endError;

    dap::Events ev;
    ev.onStopped = [&](dap::Stopped s) { stops.push_back(std::move(s)); };
    ev.onOutput = [&](std::string c, std::string t) { (c == "stdout" ? out : console) += t; };
    ev.onBreakpoints = [&](fs::path, std::vector<dap::BreakpointStatus>) { ++bpUpdates; };
    ev.onEnded = [&](int, std::string err) {
        ++ended;
        endError = std::move(err);
    };

    std::map<fs::path, std::vector<dap::Breakpoint>> bps;
    bps[appJs] = {{3, ""}};

    auto session = std::make_unique<dap::GenericSession>(std::move(opts), std::move(bps), queue.poster(), std::move(ev));
    CHECK_FALSE(session->supportsDisassembly());

    auto waitStop = [&]() -> dap::Stopped {
        const bool ok = queue.runUntil([&] { return stops.size() > seen || ended > 0; }, 30s);
        INFO("endError: ", endError, " console: ", console);
        REQUIRE(ok);
        REQUIRE(stops.size() > seen);
        return stops[seen++];
    };

    auto waitFrames = [&](int threadId) {
        std::optional<std::vector<dap::Frame>> got;
        session->stack(threadId, [&](std::vector<dap::Frame> f) { got = std::move(f); });
        REQUIRE(queue.runUntil([&] { return got.has_value(); }, 30s));
        REQUIRE_FALSE(got->empty());
        return std::move(*got);
    };

    auto waitLocals = [&](int frameId) {
        std::optional<std::vector<dap::Scope>> scopes;
        session->scopes(frameId, [&](std::vector<dap::Scope> s) { scopes = std::move(s); });
        REQUIRE(queue.runUntil([&] { return scopes.has_value(); }, 30s));
        REQUIRE_FALSE(scopes->empty());
        std::optional<std::vector<dap::Variable>> vars;
        session->variables((*scopes)[0].reference, [&](std::vector<dap::Variable> v) { vars = std::move(v); });
        REQUIRE(queue.runUntil([&] { return vars.has_value(); }, 30s));
        return std::move(*vars);
    };

    // 1 回目の停止 (i == 1)
    const auto s1 = waitStop();
    CHECK(s1.reason == "breakpoint");
    const auto f1 = waitFrames(s1.threadId);
    CHECK(core::samePath(f1[0].file, appJs));
    CHECK(f1[0].line == 3);
    const auto v1 = waitLocals(f1[0].id);
    CHECK(named(v1, "i").value == "1");

    // 再開して 2 回目の停止 (i == 2)
    session->resume();
    const auto s2 = waitStop();
    CHECK(s2.reason == "breakpoint");
    const auto f2 = waitFrames(s2.threadId);
    CHECK(core::samePath(f2[0].file, appJs));
    CHECK(f2[0].line == 3);
    const auto v2 = waitLocals(f2[0].id);
    CHECK(named(v2, "i").value == "2");

    // ブレークポイントを消して再開 → 終了
    const int prevBp = bpUpdates;
    session->setBreakpoints(appJs, {});
    // 親と子のつながりが別々に答える。親の答えだけで再開すると、子ではまだ消えていなくて、もう 1 回止まることがある
    REQUIRE(queue.runUntil([&] { return bpUpdates >= prevBp + 2; }, 10s));
    session->resume();
    {
        const bool ok = queue.runUntil([&] { return ended > 0; }, 30s);
        INFO("stops: ", stops.size(), " out: ", out, " console: ", console, " endError: ", endError);
        REQUIRE(ok);
    }
    CHECK(ended == 1);
    const std::string combined = out + console;
    INFO("output: ", combined);
    CHECK(combined.find("total 6") != std::string::npos);

    session.reset();
    // 自分が起動した node が残っていないこと
    for (int i = 0; i < 20 && countChildNodeProcesses() > 0; ++i) std::this_thread::sleep_for(50ms);
    CHECK(countChildNodeProcesses() == 0);
}
