// probe lsp <path> <source>: clangd とのつなぎが働くかを確かめる
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "core/files.h"
#include "core/i18n.h"
#include "core/post.h"
#include "core/process.h"
#include "core/text.h"
#include "lsp/client.h"
#include "probe/protocol_commands.h"
#include "project/project.h"

namespace {

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

void print(const std::string& s) {
    std::fwrite(s.data(), 1, s.size(), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

int fail(const std::string& s) {
    std::fprintf(stderr, "%s\n", s.c_str());
    return 1;
}

std::string since(Clock::time_point t) {
    return std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t).count()) + " ms";
}

// 1 始まりの 行:桁
std::string place(lsp::Pos p) { return std::to_string(p.line + 1) + ":" + std::to_string(p.col + 1); }

const char* severityName(lsp::Severity s) {
    switch (s) {
    case lsp::Severity::Error: return core::tr("エラー");
    case lsp::Severity::Warning: return core::tr("警告");
    case lsp::Severity::Info: return core::tr("情報");
    case lsp::Severity::Hint: return core::tr("提案");
    }
    return "";
}

// 定義と補完を試す場所。呼び出しがあればそれ、無ければ宣言でない語
const lsp::SemanticToken* pickToken(const std::vector<lsp::SemanticToken>& tokens) {
    const lsp::SemanticToken* other = nullptr;
    for (const auto& t : tokens) {
        if (t.declaration) continue;
        if (t.type == "function" || t.type == "method") return &t;
        if (!other && (t.type == "class" || t.type == "variable")) other = &t;
    }
    return other;
}

}  // namespace

int lspCommand(const std::vector<std::wstring>& args) {
    if (args.size() != 2) {
        std::fprintf(stderr, "%s\n", core::tr("使い方: probe lsp <パス> <ソース>"));
        return 2;
    }
    std::error_code ec;
    const fs::path path = fs::absolute(args[0], ec);
    if (ec || !fs::exists(path, ec)) {
        std::fprintf(stderr, "%s\n", core::trf("見つかりません: {}", core::toUtf8(args[0])).c_str());
        return 2;
    }
    const fs::path source = ((fs::is_directory(path, ec) ? path : path.parent_path()) / args[1]).lexically_normal();
    const auto text = core::readFile(source);
    if (!text) {
        std::fprintf(stderr, "%s\n", core::trf("読めません: {}", core::pathUtf8(source)).c_str());
        return 2;
    }

    core::EventQueue queue;
    auto start = Clock::now();
    const auto project = project::Project::open(path, queue.poster(), {});
    using project::State;
    const bool settled = queue.runUntil([&] { return project->state() == State::Ready || project->state() == State::Failed; }, 120s);
    if (!settled) return fail(core::tr("構成が 120 秒で終わりませんでした"));
    if (project->state() == State::Failed) {
        for (const auto& p : project->problems()) fail(p.title + "\n" + p.detail + "\n" + p.fix);
        return 1;
    }
    print(core::trf("構成: {}", since(start)));

    lsp::Options options;
    options.root = project->root();
    options.compileCommandsDir = project->compileCommandsDir();
    options.env = project->environment();
    if (const auto* config = project->activeConfig(); config && config->toolchain == project::Toolchain::Emscripten)
        options.queryDriver = core::findOnPath(options.env, L"em++.exe");

    std::optional<std::vector<lsp::Diagnostic>> diagnostics;
    std::optional<std::string> exit;
    lsp::Events events;
    events.onDiagnostics = [&](fs::path file, std::vector<lsp::Diagnostic> list) {
        if (core::samePath(file, source)) diagnostics = std::move(list);
    };
    events.onExit = [&](std::string reason) { exit = std::move(reason); };

    start = Clock::now();
    lsp::Client client(std::move(options), queue.poster(), std::move(events));
    client.open(source, *text);
    queue.runUntil([&] { return diagnostics || exit; }, 60s);
    if (exit) return fail(*exit);
    if (!diagnostics) return fail(core::tr("診断が 60 秒で届きませんでした"));
    print(core::trf("診断: {} 件 ({})", diagnostics->size(), since(start)));
    for (const auto& d : *diagnostics)
        print(place(d.range.start) + ": " + severityName(d.severity) + ": " + d.message + (d.code.empty() ? "" : " [" + d.code + "]"));

    // 1 回だけ呼ばれる約束のコールバックを待つ。届かなければ nullopt
    auto wait = [&]<class T>(std::type_identity<T>, auto&& call) {
        auto got = std::make_shared<std::optional<T>>();
        call([got](T v) { *got = std::move(v); });
        queue.runUntil([&] { return got->has_value(); }, 40s);
        return std::move(*got);
    };
    const auto tokens = wait(std::type_identity<std::vector<lsp::SemanticToken>>{}, [&](auto cb) { client.semanticTokens(source, cb); });
    const lsp::SemanticToken* token = tokens ? pickToken(*tokens) : nullptr;
    if (exit) return fail(*exit);
    if (!token) {
        print(core::tr("定義と補完: 試せる語がありません"));
        return 0;
    }

    const lsp::Pos at{token->line, token->col};
    start = Clock::now();
    const auto locations = wait(std::type_identity<std::vector<lsp::Location>>{}, [&](auto cb) { client.definition(source, at, cb); });
    const bool defined = locations && !locations->empty();
    print(core::trf("定義 {}: {} ({})", place(at),
                    defined ? core::pathUtf8(locations->front().file) + ":" + place(locations->front().range.start)
                            : std::string(core::tr("見つかりません")),
                    since(start)));

    start = Clock::now();
    const lsp::Pos end{token->line, token->col + token->length};
    const auto list = wait(std::type_identity<lsp::CompletionList>{}, [&](auto cb) { client.completion(source, end, '\0', cb); });
    const bool completed = list && !list->items.empty();
    std::string names;
    for (size_t i = 0; completed && i < std::min<size_t>(list->items.size(), 5); ++i) names += (i ? ", " : "") + list->items[i].label;
    print(core::trf("補完 {}: {} 件 ({}) {}", place(end), list ? list->items.size() : 0, since(start), names));
    if (exit) return fail(*exit);
    return defined && completed ? 0 : 1;
}
