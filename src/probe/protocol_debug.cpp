// probe debug <path> <target> <source:line>: デバッガを一通り動かして結果を出す
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/i18n.h"
#include "core/post.h"
#include "core/text.h"
#include "dap/session.h"
#include "probe/protocol_commands.h"
#include "project/project.h"

namespace {

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

constexpr int kOk = 0, kFailed = 1, kUsage = 2;
constexpr auto kReadyLimit = 120s;
constexpr auto kBuildLimit = std::chrono::hours(1);
constexpr auto kDebugLimit = 30s;

void print(std::string_view s, std::FILE* to = stdout) {
    std::fwrite(s.data(), 1, s.size(), to);
    std::fputc('\n', to);
}
int fail(std::string_view message, int code = kFailed) {
    std::fflush(stdout);
    print(message, stderr);
    return code;
}
int usage() { return fail(core::tr("使い方: probe debug <パス> <ターゲット> <ソース:行>"), kUsage); }

// 1 件 1 行で出す
std::string oneLine(std::string s) {
    std::replace_if(s.begin(), s.end(), [](char c) { return c == '\r' || c == '\n'; }, ' ');
    return s;
}
std::string place(const fs::path& file, int line) {
    return file.empty() ? std::string(core::tr("(ソースなし)")) : std::format("{}:{}", core::pathUtf8(file.filename()), line);
}

// デバッグの 1 回分。通知をため、待つ関数を用意する
struct Run {
    core::EventQueue& queue;
    std::optional<dap::Stopped> stop;
    std::vector<dap::BreakpointStatus> breakpoints;
    std::string programOutput;
    bool ended = false;
    int exitCode = 0;
    std::string error;
    std::unique_ptr<dap::Session> session;

    Run(core::EventQueue& q, project::LaunchSpec spec, const fs::path& source, int line) : queue(q) {
        dap::Events e;
        e.onStopped = [this](dap::Stopped s) { stop = std::move(s); };
        e.onOutput = [this](std::string category, std::string text) {
            if (category != "console") programOutput += text;
        };
        e.onBreakpoints = [this](fs::path, std::vector<dap::BreakpointStatus> list) { breakpoints = std::move(list); };
        e.onEnded = [this](int code, std::string reason) {
            ended = true;
            exitCode = code;
            error = std::move(reason);
        };
        session = std::make_unique<dap::Session>(fs::path(), std::move(spec),
                                                 std::map<fs::path, std::vector<dap::Breakpoint>>{{source, {{line, ""}}}},
                                                 queue.poster(), std::move(e));
    }
    bool waitStop() {
        queue.runUntil([&] { return stop || ended; }, kDebugLimit);
        return stop.has_value();
    }
    template <class T>
    T ask(const std::function<void(std::function<void(T)>)>& call) {
        std::optional<T> got;
        call([&](T v) { got = std::move(v); });
        queue.runUntil([&] { return got.has_value(); }, kDebugLimit + 5s);  // 必ず 1 回返る約束。念のための上限
        return got ? std::move(*got) : T{};
    }
    std::vector<dap::Frame> stack() {
        return ask<std::vector<dap::Frame>>([&](auto cb) { session->stack(stop->threadId, std::move(cb)); });
    }
    std::vector<dap::Variable> variables(int reference) {
        return ask<std::vector<dap::Variable>>([&](auto cb) { session->variables(reference, std::move(cb)); });
    }
};

void printRegisters(Run& run, int reference) {
    for (const auto& group : run.variables(reference)) {
        if (!group.name.starts_with("General")) continue;
        std::string line;
        int column = 0;
        for (const auto& r : run.variables(group.reference)) {
            if (r.value.size() != 18 && r.name != "eflags") continue;  // eax や r8d は、64 ビットのものの一部
            line += std::format("  {:<6} {:<18}", r.name, r.value);
            if (++column % 4 == 0) print(std::exchange(line, {}));
        }
        if (!line.empty()) print(line);
    }
}

int debug(core::EventQueue& queue, project::LaunchSpec spec, const fs::path& source, int line) {
    const auto start = Clock::now();
    Run run(queue, std::move(spec), source, line);
    const auto printOutput = [&] {
        if (!run.programOutput.empty()) print(core::trf("プログラムの出力:\n{}", run.programOutput));
    };
    const auto notStopped = [&] {
        printOutput();
        std::string why = run.ended ? core::trf("止まらずに終わりました (終了コード {}) {}", run.exitCode, run.error)
                                    : std::string(core::tr("30 秒たっても止まりませんでした"));
        for (const auto& b : run.breakpoints)
            if (!b.message.empty()) why += core::trf("\n  停止点 {} 行: {}", b.requestedLine, b.message);
        return fail(why);
    };
    if (!run.waitStop()) return notStopped();
    const double seconds = std::chrono::duration<double>(Clock::now() - start).count();
    print(core::trf("停止: {} {}(起動から {} 秒)", run.stop->reason,
                    run.stop->description.empty() ? std::string() : run.stop->description + " ", std::format("{:.2f}", seconds)));

    const auto frames = run.stack();
    if (frames.empty()) return fail(core::tr("スタックを取れませんでした"));
    print(core::tr("スタック:"));
    for (const auto& f : frames) print(std::format("  {}  {}  0x{:X}", f.name, place(f.file, f.line), f.address));

    const auto scopes = run.ask<std::vector<dap::Scope>>([&](auto cb) { run.session->scopes(frames[0].id, std::move(cb)); });
    const auto scope = [&](std::string_view name) {
        const auto it = std::find_if(scopes.begin(), scopes.end(), [&](const auto& s) { return s.name == name; });
        return it == scopes.end() ? 0 : it->reference;
    };
    print(core::tr("変数:"));
    if (const int locals = scope("Locals"))
        for (const auto& v : run.variables(locals)) print(std::format("  {} = {}  ({})", v.name, oneLine(v.value), v.type));
    print(core::tr("レジスタ:"));
    if (const int registers = scope("Registers")) printRegisters(run, registers);

    print(core::tr("逆アセンブル:"));
    const auto code = run.ask<std::vector<dap::Instruction>>(
        [&](auto cb) { run.session->disassemble(frames[0].address, 5, 10, std::move(cb)); });
    for (const auto& i : code)
        print(std::format("{} 0x{:X}  {:<30}  {:<50} {}", i.address == frames[0].address ? ">" : " ", i.address, i.bytes, i.text,
                          i.file.empty() ? "" : place(i.file, i.line)));
    if (code.empty()) return fail(core::tr("逆アセンブルできませんでした"));

    run.stop.reset();
    run.session->step(dap::Step::InstructionOver);
    if (!run.waitStop()) return notStopped();
    const auto after = run.stack();
    if (after.empty()) return fail(core::tr("命令ステップの後のスタックを取れませんでした"));
    print(core::trf("命令ステップ: {} → {}  {}", std::format("0x{:X}", frames[0].address), std::format("0x{:X}", after[0].address),
                    place(after[0].file, after[0].line)));

    run.session->stop();
    queue.runUntil([&] { return run.ended; }, 10s);
    printOutput();
    if (!run.ended) return fail(core::tr("終了の知らせが来ませんでした"));
    if (!run.error.empty()) return fail(core::trf("終了: {}", run.error));
    print(core::tr("終了"));
    return kOk;
}

}  // namespace

int debugCommand(const std::vector<std::wstring>& args) {
    if (args.size() != 3) return usage();
    const std::string target = core::toUtf8(args[1]);
    const size_t colon = args[2].rfind(L':');
    if (colon == std::wstring::npos || colon == 0) return usage();
    const std::wstring digits = args[2].substr(colon + 1);
    if (digits.empty() || digits.size() > 8 || digits.find_first_not_of(L"0123456789") != std::wstring::npos) return usage();
    const int line = std::stoi(digits);

    std::error_code ec;
    fs::path path = fs::absolute(args[0], ec).lexically_normal();
    if (!path.has_filename()) path = path.parent_path();  // 補完で付いた末尾の区切り
    if (!fs::exists(path, ec)) return fail(core::trf("見つかりません: {}", core::toUtf8(args[0])), kUsage);
    const fs::path base = fs::is_directory(path, ec) ? path : path.parent_path();
    const fs::path source = (base / args[2].substr(0, colon)).lexically_normal();  // 絶対パスならそのまま
    if (line < 1 || !fs::is_regular_file(source, ec)) return fail(core::trf("ソースが見つかりません: {}", core::pathUtf8(source)), kUsage);

    core::EventQueue queue;
    project::Events events;
    events.onState = [](project::State) {};
    events.onOutput = [](project::OutputKind, std::string) {};
    const auto project = project::Project::open(path, queue.poster(), std::move(events));
    const auto settled = [&] { return project->state() == project::State::Ready || project->state() == project::State::Failed; };
    if (!queue.runUntil(settled, kReadyLimit)) return fail(core::tr("120 秒たっても構成が終わりません"));
    if (project->state() == project::State::Failed) {
        for (const auto& p : project->problems()) fail(p.title + "\n" + p.detail + "\n" + p.fix);
        return kFailed;
    }
    const auto emscripten = [&] {
        const project::Config* config = project->activeConfig();
        return config && config->toolchain == project::Toolchain::Emscripten;
    };
    if (emscripten()) return fail(core::tr("WebAssembly はデバッグできません。ブラウザの開発者ツールを使ってください"));

    std::optional<project::BuildResult> built;
    project->build(target, [&](project::BuildResult r) { built = std::move(r); });
    if (!queue.runUntil([&] { return built.has_value(); }, kBuildLimit)) return fail(core::tr("ビルドが終わりません"));
    if (!built->ok) {
        for (const auto& d : built->diagnostics)
            if (d.severity == project::Severity::Error)
                fail(std::format("{}: error {}: {}", place(d.file, d.line), d.code, oneLine(d.message)));
        return fail(core::tr("ビルドに失敗しました"));
    }
    auto spec = project->launchSpec(target);
    if (!spec) return fail(core::trf("動かせるターゲットではありません: {}", target));
    return debug(queue, std::move(*spec), source, line);
}
