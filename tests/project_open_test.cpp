// Project の正解。小さなプロジェクトを一時フォルダに作り、本物の CMake / Ninja / MSVC で動かす。
// MSVC が無い環境では飛ばす
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <string>

#include "core/files.h"
#include "core/text.h"
#include "project/project.h"

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using project::State;

namespace {

void write(const fs::path& p, std::string_view s) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << s;
}

const fs::path& base() {
    static const fs::path d = [] {
        const fs::path p = fs::temp_directory_path() / (L"cpp-editor-project-" + std::to_wstring(GetCurrentProcessId()));
        fs::remove_all(p);
        fs::create_directories(p);
        SetEnvironmentVariableW(L"CPP_EDITOR_DATA", (p / L"data").c_str());
        return p;
    }();
    return d;
}

struct Opened {
    core::EventQueue q;
    std::string output, configureOutput, buildOutput;
    std::vector<State> states;
    std::unique_ptr<project::Project> p;
    explicit Opened(const fs::path& path) {
        project::Events ev;
        ev.onState = [this](State s) { states.push_back(s); };
        ev.onOutput = [this](project::OutputKind k, std::string s) {
            output += s;
            (k == project::OutputKind::Configure ? configureOutput : buildOutput) += s;
        };
        p = project::Project::open(path, q.poster(), ev);
        REQUIRE(p);
    }
    bool settle() {  // Ready か Failed に落ち着くまで
        return q.runUntil([&] { return p->state() == State::Ready || p->state() == State::Failed; }, 120s);
    }
    project::BuildResult build(const std::string& target = {}) {
        std::optional<project::BuildResult> r;
        p->build(target, [&](project::BuildResult x) { r = std::move(x); });
        CHECK(!r);  // done は build() の中から呼ばない
        REQUIRE(q.runUntil([&] { return r.has_value(); }, 120s));
        return *r;
    }
    core::RunResult launch(const std::string& target) {
        const auto spec = p->launchSpec(target);
        REQUIRE(spec);
        core::ProcessOptions o;
        o.exe = spec->exe;
        o.args = spec->args;
        o.cwd = spec->cwd;
        o.env = &spec->env;
        return core::run(o);
    }
    std::string problemText() const {
        std::string s;
        for (const auto& x : p->problems()) s += x.title + "\n" + x.detail + "\n" + x.fix + "\n";
        return s;
    }
};

bool noMsvc(const Opened& o) {
    if (o.problemText().find("MSVC") == std::string::npos) return false;
    MESSAGE("MSVC が無いので飛ばします");
    return true;
}

const project::Target* target(const project::Project& p, std::string_view name) {
    for (const auto& t : p.targets())
        if (t.name == name) return &t;
    return nullptr;
}

void makeBasic(const fs::path& r) {
    write(r / L"CMakeLists.txt",
          "cmake_minimum_required(VERSION 3.20)\nproject(basic LANGUAGES CXX)\nset(CMAKE_CXX_STANDARD 20)\n"
          "add_compile_options(/utf-8 /W4)\n"
          "add_library(util STATIC util.cpp)\nadd_executable(app main.cpp)\ntarget_link_libraries(app PRIVATE util)\n"
          "add_custom_target(hello COMMAND ${CMAKE_COMMAND} -E echo custom-ran DEPENDS util VERBATIM)\n");
    write(r / L"util.cpp", "int util(int unusedHere) { return 41; }\n");
    write(r / L"main.cpp",
          "#include <cstdio>\nint util(int);\nint main() {\n"
          "#ifdef NDEBUG\n    std::puts(\"release\");\n#else\n    std::puts(\"debug\");\n#endif\n    return util(0) - 41;\n}\n");
    write(r / L"assets/data.txt", "x");
}

std::vector<std::wstring> listFiles(const fs::path& r) {
    std::vector<std::wstring> v;
    for (fs::recursive_directory_iterator it(r), end; it != end; ++it) {
        if (it->path().filename().wstring().starts_with(core::kBuildDirPrefix)) it.disable_recursion_pending();
        else v.push_back(it->path().wstring());
    }
    std::sort(v.begin(), v.end());
    return v;
}

}  // namespace

TEST_CASE("プリセットなし: 構成、ビルド、実行、Release、再利用") {
    const fs::path root = base() / L"基本 プロジェクト";
    makeBasic(root);
    const auto before = listFiles(root);
    fs::path buildDir;
    {
        Opened o(root);
        CHECK(o.states.empty());  // 通知は必ず Post 経由
        REQUIRE(o.settle());
        if (noMsvc(o)) return;
        INFO(o.output);
        INFO(o.problemText());
        REQUIRE(o.p->state() == State::Ready);
        CHECK(!o.p->configureReused());
        CHECK(!o.configureOutput.empty());
        CHECK(o.buildOutput.empty());
        CHECK(core::samePath(o.p->root(), root));
        const auto& cfgs = o.p->configs();
        REQUIRE((cfgs.size() == 3 || cfgs.size() == 6));
        CHECK(cfgs[0].id == "debug");
        CHECK(cfgs[0].name == "Dev (MSVC)");
        CHECK(cfgs[0].toolchain == project::Toolchain::Msvc);
        CHECK(!cfgs[0].release);
        CHECK(cfgs[1].id == "release");
        CHECK(cfgs[1].name == "Release (MSVC)");
        CHECK(cfgs[1].toolchain == project::Toolchain::Msvc);
        CHECK(cfgs[1].release);
        CHECK(cfgs[2].id == "relwithdebinfo");
        CHECK(cfgs[2].name == "RelWithDebInfo (MSVC)");
        CHECK(cfgs[2].toolchain == project::Toolchain::Msvc);
        CHECK(cfgs[2].release);
        if (cfgs.size() == 6) {
            CHECK(cfgs[3].id == "clang-debug");
            CHECK(cfgs[3].name == "Dev (LLVM)");
            CHECK(cfgs[3].toolchain == project::Toolchain::ClangCl);
            CHECK(!cfgs[3].release);
            CHECK(cfgs[4].id == "clang-release");
            CHECK(cfgs[4].name == "Release (LLVM)");
            CHECK(cfgs[4].toolchain == project::Toolchain::ClangCl);
            CHECK(cfgs[4].release);
            CHECK(cfgs[5].id == "clang-relwithdebinfo");
            CHECK(cfgs[5].name == "RelWithDebInfo (LLVM)");
            CHECK(cfgs[5].toolchain == project::Toolchain::ClangCl);
            CHECK(cfgs[5].release);
        }
        REQUIRE(o.p->activeConfig());
        CHECK(o.p->activeConfig()->id == "debug");
        buildDir = o.p->activeConfig()->buildDir;
        CHECK(core::samePath(buildDir, root / L"cmake-build-presto-debug"));
        CHECK(core::samePath(o.p->compileCommandsDir(), buildDir));
        CHECK(fs::exists(buildDir / L"compile_commands.json"));
        CHECK(core::readFile(buildDir / L".gitignore").value_or("").ends_with("\n*\n"));

        const auto env = o.p->environment();
        for (auto exe : {L"cl.exe", L"cmake.exe", L"ninja.exe", L"clangd.exe"}) CHECK(!core::findOnPath(env, exe).empty());

        const auto* app = target(*o.p, "app");
        const auto* util = target(*o.p, "util");
        const auto* hello = target(*o.p, "hello");
        REQUIRE(app);
        REQUIRE(util);
        REQUIRE(hello);
        CHECK(app->type == "EXECUTABLE");
        CHECK(app->runnable);
        CHECK(app->artifact.filename() == L"app.exe");
        CHECK(app->artifact.is_absolute());
        CHECK(util->type == "STATIC_LIBRARY");
        CHECK(!util->runnable);
        CHECK(hello->type == "UTILITY");
        CHECK(hello->runnable);
        CHECK(!o.p->launchSpec("util"));
        CHECK(!o.p->launchSpec("無い名前"));

        auto r = o.build();
        INFO(o.output);
        CHECK(r.ok);
        CHECK(!o.buildOutput.empty());
        REQUIRE(r.diagnostics.size() == 1);
        CHECK(r.diagnostics[0].code == "C4100");
        CHECK(core::samePath(r.diagnostics[0].file, root / L"util.cpp"));
        auto run = o.launch("app");
        CHECK(run.exitCode == 0);
        CHECK(run.out.starts_with("debug"));

        // 何もコンパイルし直さなくても、残っている警告は返す
        r = o.build();
        CHECK(r.ok);
        CHECK(r.diagnostics.size() == 1);

        // UTILITY は build では依存先だけを作り、本体は launchSpec で動かす
        o.output.clear();
        r = o.build("hello");
        CHECK(r.ok);
        CHECK(o.output.find("custom-ran") == std::string::npos);
        run = o.launch("hello");
        CHECK(run.exitCode == 0);
        CHECK(run.out.find("custom-ran") != std::string::npos);

        // Release の compile_commands だけを用意する。今の構成は変わらない
        std::optional<std::optional<fs::path>> rel;
        o.p->prepareRelease([&](std::optional<fs::path> d) { rel = d; });
        REQUIRE(o.q.runUntil([&] { return rel.has_value(); }, 120s));
        REQUIRE(*rel);
        CHECK(o.p->activeConfig()->id == "debug");
        const auto cc = project::findCompileCommand(**rel, root / L"main.cpp");
        REQUIRE(cc);
        for (auto a : {L"/O2", L"/Ob2", L"/DNDEBUG", L"/Zi"}) CHECK(std::find(cc->args.begin(), cc->args.end(), a) != cc->args.end());

        o.p->setActiveConfig("release");
        REQUIRE(o.q.runUntil([&] { return o.p->state() == State::Ready && o.p->activeConfig()->id == "release"; }, 120s));
        CHECK(o.build("app").ok);
        CHECK(o.launch("app").out.starts_with("release"));
        CHECK(fs::exists(target(*o.p, "app")->artifact.parent_path() / L"app.pdb"));
    }
    CHECK(listFiles(root) == before);  // 元のフォルダに何も書かない

    // 開き直し: 構成を覚えていて、CMake を動かさずにすぐ Ready になる
    const auto t0 = std::chrono::steady_clock::now();
    Opened o(root);
    REQUIRE(o.settle());
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    MESSAGE("2 回目の Ready まで " << ms << " ms");
    CHECK(o.p->state() == State::Ready);
    CHECK(o.p->configureReused());
    CHECK(o.configureOutput.empty());
    CHECK(o.p->activeConfig()->id == "release");
    CHECK(target(*o.p, "app"));
    CHECK(std::find(o.states.begin(), o.states.end(), State::Configuring) == o.states.end());
    CHECK(ms < 1000);
    CHECK(o.build().ok);
}

TEST_CASE("RelWithDebInfo と LLVM (clang-cl) の構成・ビルド・アセンブリ・記憶") {
    const fs::path root = base() / L"configs6";
    makeBasic(root);
    bool hasClang = false;
    {
        Opened o(root);
        REQUIRE(o.settle());
        if (noMsvc(o)) return;
        REQUIRE(o.p->state() == State::Ready);
        CHECK(!o.p->configureReused());
        CHECK(!o.configureOutput.empty());
        CHECK(o.buildOutput.empty());

        o.p->setActiveConfig("relwithdebinfo");
        REQUIRE(o.q.runUntil([&] { return o.p->state() == State::Ready && o.p->activeConfig()->id == "relwithdebinfo"; }, 120s));
        CHECK(o.build("app").ok);
        CHECK(o.launch("app").out.starts_with("release"));
        CHECK(fs::exists(target(*o.p, "app")->artifact.parent_path() / L"app.pdb"));

        hasClang = std::any_of(o.p->configs().begin(), o.p->configs().end(),
                               [](const project::Config& c) { return c.id == "clang-debug"; });
        if (!hasClang) {
            MESSAGE("clang-cl が無いので LLVM のテストを飛ばします");
            return;
        }
        o.p->setActiveConfig("clang-debug");
        REQUIRE(o.q.runUntil([&] { return o.p->state() == State::Ready && o.p->activeConfig()->id == "clang-debug"; }, 120s));
        CHECK(!core::findOnPath(o.p->environment(), L"clang-cl.exe").empty());
        const auto built = o.build("app");
        INFO(o.output);
        CHECK(built.ok);
        CHECK(o.launch("app").out.starts_with("debug"));
        CHECK(fs::exists(target(*o.p, "app")->artifact.parent_path() / L"app.pdb"));

        // LLVM 構成を選んでいても、prepareRelease は MSVC の Release を用意する
        std::optional<std::optional<fs::path>> rel;
        o.p->prepareRelease([&](std::optional<fs::path> d) { rel = d; });
        REQUIRE(o.q.runUntil([&] { return rel.has_value(); }, 120s));
        REQUIRE(*rel);
        CHECK(o.p->activeConfig()->id == "clang-debug");
        const auto cc = project::findCompileCommand(**rel, root / L"main.cpp");
        REQUIRE(cc);
        CHECK(core::samePath(fs::path(cc->args[0]).stem(), L"cl"));
        for (auto a : {L"/O2", L"/Ob2", L"/DNDEBUG", L"/Zi"}) CHECK(std::find(cc->args.begin(), cc->args.end(), a) != cc->args.end());

        o.p->setActiveConfig("clang-release");
        REQUIRE(o.q.runUntil([&] { return o.p->state() == State::Ready && o.p->activeConfig()->id == "clang-release"; }, 120s));
        CHECK(o.build("app").ok);
        CHECK(o.launch("app").out.starts_with("release"));
        CHECK(fs::exists(target(*o.p, "app")->artifact.parent_path() / L"app.pdb"));
    }
    if (hasClang) {
        Opened o(root);
        REQUIRE(o.settle());
        CHECK(o.p->state() == State::Ready);
        CHECK(o.p->configureReused());
        CHECK(o.configureOutput.empty());
        REQUIRE(o.p->activeConfig());
        CHECK(o.p->activeConfig()->id == "clang-release");
    }
}

TEST_CASE("CMakeLists.txt の変更を自分で検知する。壊れても前のターゲットは残る") {
    const fs::path root = base() / L"watch";
    makeBasic(root);
    Opened o(root);
    REQUIRE(o.settle());
    if (noMsvc(o)) return;
    REQUIRE(o.p->state() == State::Ready);
    const std::string good = *core::readFile(root / L"CMakeLists.txt");

    write(root / L"CMakeLists.txt", good + "add_executable(second main.cpp)\ntarget_link_libraries(second util)\n");
    CHECK(o.q.runUntil([&] { return o.p->state() == State::Ready && target(*o.p, "second"); }, 60s));

    write(root / L"CMakeLists.txt", good + "target_link_libraries(nothing PRIVATE x)\n");
    REQUIRE(o.q.runUntil([&] { return o.p->state() == State::Failed; }, 60s));
    REQUIRE(!o.p->problems().empty());
    CHECK(!o.p->problems()[0].fix.empty());
    CHECK(target(*o.p, "app"));
    const auto r = o.build();
    CHECK(!r.ok);
    REQUIRE(!r.diagnostics.empty());
    CHECK(r.diagnostics[0].code == "CMake");
    CHECK(core::samePath(r.diagnostics[0].file, root / L"CMakeLists.txt"));

    write(root / L"CMakeLists.txt", good);
    CHECK(o.q.runUntil([&] { return o.p->state() == State::Ready; }, 60s));
    CHECK(o.p->problems().empty());
}

TEST_CASE("コンパイルエラーと中止") {
    const fs::path root = base() / L"errors";
    makeBasic(root);
    write(root / L"util.cpp", "int util(int) { return nope; }\n");
    Opened o(root);
    REQUIRE(o.settle());
    if (noMsvc(o)) return;
    auto r = o.build();
    CHECK(!r.ok);
    CHECK(!r.canceled);
    REQUIRE(r.diagnostics.size() == 1);
    CHECK(r.diagnostics[0].code == "C2065");

    // 直したら消える
    write(root / L"util.cpp", "int util(int) { return 41; }\n");
    r = o.build();
    CHECK(r.ok);
    CHECK(r.diagnostics.empty());

    // 続けて build すると前のものは canceled で終わる
    int canceled = 0, done = 0;
    write(root / L"util.cpp", "int util(int) { return 41; } // 変更\n");
    o.p->build("", [&](project::BuildResult x) { canceled += x.canceled; ++done; });
    o.p->build("", [&](project::BuildResult x) { CHECK(x.ok); ++done; });
    REQUIRE(o.q.runUntil([&] { return done == 2; }, 60s));
    CHECK(canceled == 1);
    o.p->build("", [&](project::BuildResult) { ++done; });
    o.p.reset();  // 破棄したら、もう呼ばれない
    o.q.runUntil([] { return false; }, 1000ms);
    CHECK(done == 2);
}

TEST_CASE("プリセットあり (MSVC)") {
    const fs::path root = base() / L"preset";
    makeBasic(root);
    write(root / L"more.json", R"({"version":6,"configurePresets":[{"name":"rel","hidden":true,"cacheVariables":{"CMAKE_BUILD_TYPE":"RelWithDebInfo"}}]})");
    write(root / L"CMakePresets.json", R"({"version":6,"include":["more.json"],"configurePresets":[
 {"name":"base","hidden":true,"generator":"Ninja","binaryDir":"${sourceDir}/out/${presetName}"},
 {"name":"dev","displayName":"開発用","inherits":"base","cacheVariables":{"CMAKE_BUILD_TYPE":"Debug"}},
 {"name":"fast","inherits":["base","rel"]},
 {"name":"linux","inherits":"base","condition":{"type":"equals","lhs":"${hostSystemName}","rhs":"Linux"}}]})");
    Opened o(root);
    REQUIRE(o.settle());
    if (noMsvc(o)) return;
    INFO(o.output);
    INFO(o.problemText());
    REQUIRE(o.p->state() == State::Ready);
    REQUIRE(o.p->configs().size() == 2);  // hidden と、条件に合わないものは出さない
    CHECK(o.p->configs()[0].id == "dev");
    CHECK(o.p->configs()[0].name == "開発用");
    CHECK(o.p->configs()[0].fromPreset);
    CHECK(!o.p->configs()[0].release);
    CHECK(core::samePath(o.p->configs()[0].buildDir, root / L"out/dev"));
    CHECK(o.p->configs()[1].id == "fast");
    CHECK(o.p->configs()[1].name == "fast");
    CHECK(o.p->configs()[1].release);
    CHECK(o.build("app").ok);
    CHECK(o.launch("app").exitCode == 0);
}

TEST_CASE("単独の .cpp") {
    const fs::path file = base() / L"単独 ファイル" / L"あ.cpp";
    write(file, "#include \"near.h\"\n#include <print>\nint main() { std::println(\"値 {}\", kNear); }\n");
    write(file.parent_path() / L"near.h", "#pragma once\ninline constexpr int kNear = 7;\n");
    Opened o(file);
    REQUIRE(o.settle());
    if (noMsvc(o)) return;
    INFO(o.output);
    INFO(o.problemText());
    REQUIRE(o.p->state() == State::Ready);
    CHECK(core::samePath(o.p->root(), file.parent_path()));
    REQUIRE(o.p->targets().size() == 1);
    const auto name = o.p->targets()[0].name;
    CHECK(o.p->targets()[0].runnable);
    CHECK(o.build().ok);
    CHECK(o.launch(name).out.find("値 7") != std::string::npos);
    CHECK(project::findCompileCommand(o.p->compileCommandsDir(), file));
    CHECK(listFiles(file.parent_path()).size() == 2);
}

TEST_CASE("開けないもの") {
    {
        const fs::path root = base() / L"empty";
        fs::create_directories(root);
        Opened o(root);
        REQUIRE(o.settle());
        CHECK(o.p->state() == State::Failed);
        REQUIRE(o.p->problems().size() == 1);
        CHECK(o.p->problems()[0].title == "CMakeLists.txt がありません");
        CHECK(!o.p->launchSpec("app"));
        CHECK(!o.build().ok);
    }
    {
        const fs::path root = base() / L"badpreset";
        makeBasic(root);
        write(root / L"CMakePresets.json", "{ bad");
        Opened o(root);
        REQUIRE(o.settle());
        CHECK(o.p->state() == State::Failed);
        REQUIRE(!o.p->problems().empty());
        CHECK(o.problemText().find("CMakePresets.json") != std::string::npos);
    }
}

TEST_CASE("検出の途中ですぐ閉じても落ちない") {
    const fs::path root = base() / L"quick";
    makeBasic(root);
    for (int i = 0; i < 5; ++i) {
        Opened o(root);
        o.q.runUntil([] { return false; }, std::chrono::milliseconds(i * 60));
    }
}

TEST_CASE("clearCache と removeBuildFiles: 本物の構成とビルド") {
    const fs::path root = base() / L"cleanup-real";
    makeBasic(root);
    Opened o(root);
    REQUIRE(o.settle());
    if (noMsvc(o)) return;
    REQUIRE(o.p->state() == State::Ready);
    const fs::path buildDir = o.p->activeConfig()->buildDir;
    REQUIRE(fs::exists(buildDir / L"CMakeCache.txt"));
    REQUIRE(o.build("app").ok);

    // 1. clearCache: 対象を数えてから消し、再構成して Ready になりビルドが通る
    std::optional<project::CleanupPlan> cachePlan;
    o.p->inspectCleanup(project::CleanupKind::Cache, [&](project::CleanupPlan pl) { cachePlan = std::move(pl); });
    REQUIRE(o.q.runUntil([&] { return cachePlan.has_value(); }, 30s));
    CHECK(cachePlan->bytes > 0);
    CHECK(cachePlan->targets.size() >= 2);

    std::optional<project::CleanupResult> cacheRes;
    o.p->clearCache([&](project::CleanupResult r) { cacheRes = std::move(r); });
    REQUIRE(o.q.runUntil([&] { return cacheRes.has_value(); }, 120s));
    CHECK(cacheRes->failures.empty());
    CHECK(cacheRes->freedBytes > 0);
    CHECK(o.p->state() == State::Ready);
    CHECK(fs::exists(buildDir / L"CMakeCache.txt"));
    CHECK(o.build("app").ok);

    // 2. removeBuildFiles: フォルダが消え、CMakeLists.txt を書き換えても自動で作らず、build で作り直して成功
    std::optional<project::CleanupResult> rmRes;
    o.p->removeBuildFiles([&](project::CleanupResult r) { rmRes = std::move(r); });
    REQUIRE(o.q.runUntil([&] { return rmRes.has_value(); }, 30s));
    CHECK(rmRes->failures.empty());
    CHECK(rmRes->freedBytes > 0);
    CHECK_FALSE(fs::exists(buildDir));
    CHECK(o.p->compileCommandsDir().empty());
    CHECK(o.p->state() == State::Ready);

    const std::string good = *core::readFile(root / L"CMakeLists.txt");
    write(root / L"CMakeLists.txt", good + "# comment\n");
    o.q.runUntil([] { return false; }, 1200ms);
    CHECK_FALSE(fs::exists(buildDir));  // 自動では作り直さない
    CHECK(o.p->compileCommandsDir().empty());

    const auto built = o.build("app");
    INFO(o.output);
    CHECK(built.ok);
    CHECK(fs::exists(buildDir / L"CMakeCache.txt"));
    CHECK(core::samePath(o.p->compileCommandsDir(), buildDir));
}
