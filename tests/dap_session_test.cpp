// 実物の CodeLLDB で確かめる。要るもの: tools/codelldb と MSVC
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include <algorithm>
#include <optional>

#include "core/json.h"
#include "dap/session.h"
#include "data/protocol/support.h"

using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

const fs::path& source() {
    static const fs::path p = support::dataFile("debuggee.cpp").lexically_normal().make_preferred();
    return p;
}
const fs::path& debuggee(bool incremental = true) {
    static const fs::path a = support::buildDebuggee(source(), support::workDir(L"dap 増分"), true);
    static const fs::path b = support::buildDebuggee(source(), support::workDir(L"dap 通常"), false);
    return incremental ? a : b;
}
int lineOf(const char* tag) { return support::markedLine(source(), tag); }

struct Run {
    core::EventQueue queue;
    std::vector<dap::Stopped> stops;
    size_t seen = 0;
    int continued = 0;
    std::map<int, dap::BreakpointStatus> status;  // 要求した行 → 最後の状態
    std::string out, err, console;
    int ended = 0, exitCode = -999;
    std::string error;
    std::unique_ptr<dap::Session> session;

    Run(std::vector<std::wstring> args, std::vector<dap::Breakpoint> bps, fs::path exe = debuggee(), fs::path adapter = {}) {
        project::LaunchSpec spec;
        spec.exe = exe;
        spec.args = std::move(args);
        spec.cwd = fs::exists(exe) ? exe.parent_path() : core::exeDir();
        spec.env = support::vcEnvironment();
        dap::Events e;
        e.onStopped = [this](dap::Stopped s) { stops.push_back(std::move(s)); };
        e.onContinued = [this] { ++continued; };
        e.onOutput = [this](std::string c, std::string t) { (c == "stdout" ? out : c == "stderr" ? err : console) += t; };
        e.onBreakpoints = [this](fs::path f, std::vector<dap::BreakpointStatus> l) {
            CHECK(core::samePath(f, source()));
            for (auto& b : l) status[b.requestedLine] = b;
        };
        e.onEnded = [this](int c, std::string er) { ++ended; exitCode = c; error = std::move(er); };
        std::map<fs::path, std::vector<dap::Breakpoint>> all;
        if (!bps.empty()) all[source()] = std::move(bps);
        session = std::make_unique<dap::Session>(std::move(adapter), std::move(spec), std::move(all), queue.poster(), std::move(e));
    }
    dap::Stopped stopped() {
        const bool ok = queue.runUntil([&] { return stops.size() > seen || ended; }, 30s);
        INFO("error: ", error, " console: ", console);
        REQUIRE(ok);
        REQUIRE(stops.size() > seen);
        return stops[seen++];
    }
    void waitEnd() { REQUIRE(queue.runUntil([&] { return ended > 0; }, 30s)); }

    template <class T, class F>
    T wait(F&& call) {
        std::optional<T> got;
        int calls = 0;
        call([&](T v) { got = std::move(v); ++calls; });
        REQUIRE(queue.runUntil([&] { return got.has_value(); }, 30s));
        CHECK(calls == 1);
        return std::move(*got);
    }
    std::vector<dap::Frame> stack(int thread) {
        auto f = wait<std::vector<dap::Frame>>([&](auto cb) { session->stack(thread, cb); });
        REQUIRE_FALSE(f.empty());
        return f;
    }
    std::vector<dap::Variable> vars(int ref) { return wait<std::vector<dap::Variable>>([&](auto cb) { session->variables(ref, cb); }); }
    std::vector<dap::Variable> locals(int frame) {
        const auto s = wait<std::vector<dap::Scope>>([&](auto cb) { session->scopes(frame, cb); });
        REQUIRE_FALSE(s.empty());
        CHECK(s[0].name == "Locals");
        return vars(s[0].reference);
    }
    std::pair<dap::Variable, std::string> eval(const std::string& e, int frame) {
        std::optional<std::pair<dap::Variable, std::string>> got;
        session->evaluate(e, frame, [&](dap::Variable v, std::string er) { got = {std::move(v), std::move(er)}; });
        REQUIRE(queue.runUntil([&] { return got.has_value(); }, 30s));
        return *got;
    }
};

const dap::Variable& named(const std::vector<dap::Variable>& list, std::string_view name) {
    const auto it = std::find_if(list.begin(), list.end(), [&](const auto& v) { return v.name == name; });
    INFO("名前: ", std::string(name));
    REQUIRE(it != list.end());
    return *it;
}

}  // namespace

TEST_CASE("停止・スタック・変数・標準出力・終了コード") {
    Run r({L"引数 と空白", L"a\"b"}, {{lineOf("ready"), ""}, {lineOf("end"), ""}, {8, ""}});
    const auto s = r.stopped();
    CHECK(s.reason == "breakpoint");
    CHECK(s.threadId != 0);
    REQUIRE(r.status.count(lineOf("ready")));
    CHECK(r.status[lineOf("ready")].verified);
    CHECK(r.status[lineOf("ready")].actualLine == lineOf("ready"));
    CHECK_FALSE(r.status[8].verified);  // 命令の無い行

    const auto frames = r.stack(s.threadId);
    CHECK(frames[0].name.find("main") != std::string::npos);
    CHECK(core::samePath(frames[0].file, source()));
    CHECK(frames[0].line == lineOf("ready"));
    CHECK(frames[0].address != 0);
    // CRT の枠はソースが手元に無い。逆アセンブルの行番号を、ソースの行のように見せない
    const auto crt = std::find_if(frames.begin(), frames.end(), [](const auto& f) { return f.name.find("invoke_main") != std::string::npos; });
    REQUIRE(crt != frames.end());
    CHECK(crt->file.empty());
    CHECK(crt->line == 0);

    const auto v = r.locals(frames[0].id);
    CHECK(named(v, "argc").value == "3");
    CHECK(named(v, "text").value == "\"hello\"");
    CHECK(named(v, "japanese").value == "\"日本語の文字列\"");
    CHECK(named(v, "longText").value.find("longer than the small buffer") != std::string::npos);
    CHECK(named(v, "wide").value.find("ワイド文字") != std::string::npos);
    CHECK(named(v, "raw").value.find("生の文字列") != std::string::npos);
    CHECK(named(v, "color").value == "Green");
    CHECK(named(v, "numbers").value.find("size=3") != std::string::npos);
    const auto numbers = r.vars(named(v, "numbers").reference);
    CHECK(named(numbers, "[1]").value == "20");
    const auto ages = r.vars(named(v, "ages").reference);
    CHECK(named(ages, "[0]").value.find("alice") != std::string::npos);
    CHECK(named(v, "points").reference != 0);

    r.session->resume();
    CHECK(r.stopped().reason == "breakpoint");
    r.session->resume();
    r.waitEnd();
    CHECK(r.ended == 1);
    CHECK(r.exitCode == 7);
    CHECK(r.error.empty());
    CHECK(r.out.find("start 開始") != std::string::npos);
    CHECK(r.out.find("sum=5 total=45 hello") != std::string::npos);
    CHECK(r.err.find("stderr の行") != std::string::npos);
    CHECK(r.out.find("Content-Length") == std::string::npos);
    CHECK(r.continued >= 2);
}

TEST_CASE("条件付き停止・式・値の変更") {
    Run r({}, {{lineOf("loop"), "i == 5"}});
    auto s = r.stopped();
    const auto frames = r.stack(s.threadId);
    auto v = r.locals(frames[0].id);
    CHECK(named(v, "i").value == "5");
    CHECK(named(v, "total").value == "10");
    CHECK(r.eval("total + i", frames[0].id).first.value == "15");
    CHECK(r.eval("add(1, 2)", frames[0].id).first.value == "3");  // 簡易式で失敗したら /nat で試す
    const auto bad = r.eval("nosuch", frames[0].id);
    CHECK(bad.second.find("nosuch") != std::string::npos);

    const auto scopes = r.wait<std::vector<dap::Scope>>([&](auto cb) { r.session->scopes(frames[0].id, cb); });
    std::optional<std::pair<std::string, std::string>> set;
    r.session->setVariable(scopes[0].reference, "total", "100", [&](dap::Variable x, std::string e) { set = {x.value, e}; });
    REQUIRE(r.queue.runUntil([&] { return set.has_value(); }, 10s));
    CHECK(set->first == "100");
    CHECK(set->second.empty());
    set.reset();
    r.session->setVariable(scopes[0].reference, "total", "zzz", [&](dap::Variable x, std::string e) { set = {x.value, e}; });
    REQUIRE(r.queue.runUntil([&] { return set.has_value(); }, 10s));
    CHECK_FALSE(set->second.empty());

    r.session->resume();
    r.waitEnd();
    CHECK(r.out.find("total=135") != std::string::npos);
}

TEST_CASE("ステップ: 関数に入る・次の行・出る") {
    for (const bool incremental : {true, false}) {
        CAPTURE(incremental);  // /INCREMENTAL だと呼び出しが jmp の踏み台を経由する
        Run r({}, {{lineOf("call"), ""}}, debuggee(incremental));
        const int thread = r.stopped().threadId;
        r.session->step(dap::Step::Into);
        auto s = r.stopped();
        CHECK(s.reason == "step");
        auto f = r.stack(thread);
        CHECK(f[0].name.find("add") != std::string::npos);
        CHECK(core::samePath(f[0].file, source()));
        while (r.stack(thread)[0].line < lineOf("add")) { r.session->step(dap::Step::Over); r.stopped(); }
        r.session->step(dap::Step::Over);
        r.stopped();
        CHECK(r.stack(thread)[0].line == lineOf("add") + 1);
        r.session->step(dap::Step::Out);
        r.stopped();
        f = r.stack(thread);
        CHECK(f[0].name.find("main") != std::string::npos);
        while (r.stack(thread)[0].line == lineOf("call")) { r.session->step(dap::Step::Over); r.stopped(); }
        CHECK(r.stack(thread)[0].line == lineOf("call") + 1);
    }
}

TEST_CASE("ステップ: 標準ライブラリやソースの無い関数には入らない") {
    Run r({}, {{lineOf("text"), ""}});
    const int thread = r.stopped().threadId;
    const int start = r.stack(thread)[0].line;
    r.session->step(dap::Step::Into);
    r.stopped();
    const auto f = r.stack(thread);
    CHECK(core::samePath(f[0].file, source()));
    CHECK(f[0].line >= start);
    CHECK(f[0].line <= start + 1);
}

TEST_CASE("逆アセンブル・レジスタ・命令ステップ") {
    Run r({}, {{lineOf("call"), ""}});
    const int thread = r.stopped().threadId;
    const auto f = r.stack(thread);
    const auto code = r.wait<std::vector<dap::Instruction>>([&](auto cb) { r.session->disassemble(f[0].address, 5, 20, cb); });
    const auto here = std::find_if(code.begin(), code.end(), [&](const auto& i) { return i.address == f[0].address; });
    REQUIRE(here != code.end());
    CHECK(here - code.begin() <= 5);
    CHECK(code.end() - here > 10);
    CHECK(here->line == lineOf("call"));
    CHECK(core::samePath(here->file, source()));
    CHECK(here->text.starts_with("mov "));  // Intel 記法
    CHECK(here->text.find('%') == std::string::npos);
    CHECK(here->text.find("  ") == std::string::npos);  // 桁揃えの空白は詰める
    CHECK_FALSE(here->bytes.empty());
    CHECK(here->bytes.back() != ' ');
    CHECK(here->function.find("main") != std::string::npos);
    CHECK(std::all_of(here, code.end(), [](const auto& i) { return i.line == 0 || !i.file.empty(); }));

    r.session->step(dap::Step::InstructionOver);
    CHECK(r.stopped().reason == "step");
    CHECK(r.stack(thread)[0].address == (here + 1)->address);

    const auto scopes = r.wait<std::vector<dap::Scope>>([&](auto cb) { r.session->scopes(f[0].id, cb); });
    const auto regs = std::find_if(scopes.begin(), scopes.end(), [](const auto& x) { return x.name == "Registers"; });
    REQUIRE(regs != scopes.end());
    const auto groups = r.vars(regs->reference);
    REQUIRE_FALSE(groups.empty());
    const auto general = r.vars(groups[0].reference);
    CHECK(std::stoull(named(general, "rip").value, nullptr, 16) == (here + 1)->address);
    named(general, "rax");

    const auto bad = r.wait<std::vector<dap::Instruction>>([&](auto cb) { r.session->disassemble(0x10, 0, 3, cb); });
    CHECK(bad.empty());
}

TEST_CASE("例外とアクセス違反で止まる。続けると、例外を無かったことにせず終わる") {
    Run r({L"throw"}, {});
    auto s = r.stopped();
    CHECK(s.reason == "exception");
    CHECK_FALSE(s.description.empty());
    auto f = r.stack(s.threadId);
    const auto mine = std::find_if(f.begin(), f.end(), [](const auto& x) { return !x.file.empty(); });
    REQUIRE(mine != f.end());
    CHECK(mine->line == lineOf("throw"));
    r.session->resume();
    r.waitEnd();
    CHECK(r.out.find("sum=") == std::string::npos);
    CHECK_FALSE(r.error.empty());
    CHECK(r.ended == 1);

    Run n({L"null"}, {});
    s = n.stopped();
    CHECK(s.reason == "exception");
    CHECK(n.stack(s.threadId)[0].line == lineOf("null"));
}

TEST_CASE("自分で捕まえる例外では止まらない") {
    Run r({L"catch"}, {});
    r.waitEnd();
    CHECK(r.stops.empty());
    CHECK(r.exitCode == 7);
    CHECK(r.out.find("caught 捕まえる") != std::string::npos);
}

TEST_CASE("__debugbreak は例外ではなく、そのまま続けられる") {
    Run r({L"break"}, {});
    r.stopped();
    r.session->resume();
    r.waitEnd();
    CHECK(r.exitCode == 7);
    CHECK(r.error.empty());
}

TEST_CASE("実行中に: 停止点の追加と削除・一時停止・終了") {
    Run r({L"spin"}, {});
    REQUIRE(r.queue.runUntil([&] { return r.out.find("start") != std::string::npos; }, 30s));
    const int inLoop = support::markedLine(source(), "break") + 3;  // while (go)
    // 表記が違っても同じファイルとして扱う
    std::wstring other = source().wstring();
    std::transform(other.begin(), other.end(), other.begin(), [](wchar_t c) { return c == L'\\' ? L'/' : static_cast<wchar_t>(towlower(c)); });
    r.session->setBreakpoints(other, {{inLoop, ""}});
    CHECK(r.stopped().reason == "breakpoint");
    r.session->setBreakpoints(source(), {});
    const int before = r.continued;
    r.session->resume();
    REQUIRE(r.queue.runUntil([&] { return r.continued > before; }, 10s));
    r.queue.runUntil([&] { return r.stops.size() > r.seen; }, 500ms);
    CHECK(r.stops.size() == r.seen);  // 消した停止点では止まらない
    r.session->pause();
    const auto s = r.stopped();
    CHECK(s.reason == "pause");
    CHECK_FALSE(r.wait<std::vector<dap::Thread>>([&](auto cb) { r.session->threads(cb); }).empty());
    r.session->resume();
    r.session->stop();
    r.waitEnd();
    CHECK(r.ended == 1);
    CHECK(r.error.empty());
    CHECK(r.wait<std::vector<dap::Frame>>([&](auto cb) { r.session->stack(s.threadId, cb); }).empty());  // 終わった後も必ず返る
}

TEST_CASE("起動できないとき") {
    Run noExe({}, {}, core::exeDir() / L"ありません.exe");
    noExe.waitEnd();
    CHECK(noExe.ended == 1);
    CHECK_FALSE(noExe.error.empty());
    Run noAdapter({}, {}, debuggee(), core::exeDir() / L"ありません-adapter.exe");
    noAdapter.waitEnd();
    CHECK(noAdapter.ended == 1);
    CHECK_FALSE(noAdapter.error.empty());
}

TEST_CASE("破棄すると、動いているプログラムも残らず、すぐ終わる") {
    const fs::path exe = support::workDir(L"dap 破棄") / L"残らない.exe";
    fs::copy_file(debuggee(), exe);
    Run r({L"spin"}, {}, exe);
    REQUIRE(r.queue.runUntil([&] { return r.out.find("start") != std::string::npos; }, 30s));
    CHECK(DeleteFileW(exe.c_str()) == 0);  // 動いている exe は消せない
    bool called = false;
    r.session->threads([&](auto) { called = true; });
    const auto t = std::chrono::steady_clock::now();
    r.session.reset();
    CHECK(std::chrono::steady_clock::now() - t < 600ms);
    r.queue.runUntil([] { return false; }, 500ms);
    CHECK_FALSE(called);
    CHECK(r.ended == 0);
    CHECK(DeleteFileW(exe.c_str()) != 0);
}
