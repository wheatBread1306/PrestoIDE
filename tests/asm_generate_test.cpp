// Generator の正解。偽の Project と本物の cl を使う。PATH に cl が無ければ飛ばす (scripts/build.ps1 経由なら通る)
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <string>

#include "asm/asm_view.h"
#include "core/files.h"
#include "core/text.h"

namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {

struct FakeProject : project::Project {
    fs::path dir, cc;
    project::Config cfg;
    std::vector<project::Problem> problems_;
    std::vector<project::Config> configs_;
    std::vector<project::Target> targets_;
    const fs::path& root() const override { return dir; }
    project::State state() const override { return project::State::Ready; }
    bool configureReused() const override { return false; }
    const std::vector<project::Problem>& problems() const override { return problems_; }
    const std::vector<project::Config>& configs() const override { return configs_; }
    const project::Config* activeConfig() const override { return &cfg; }
    void setActiveConfig(const std::string&) override {}
    const std::vector<project::Target>& targets() const override { return targets_; }
    void reconfigure() override {}
    void build(const std::string&, std::function<void(project::BuildResult)>) override {}
    void cancelBuild() override {}
    std::optional<project::LaunchSpec> launchSpec(const std::string&) const override { return {}; }
    core::Environment environment() const override { return core::currentEnvironment(); }
    fs::path compileCommandsDir() const override { return cc; }
    void prepareRelease(std::function<void(std::optional<fs::path>)> done) override {
        if (cc.empty()) done(std::nullopt);
        else done(cc);
    }
    void inspectCleanup(project::CleanupKind, std::function<void(project::CleanupPlan)> done) override {
        if (done) done({});
    }
    void clearCache(std::function<void(project::CleanupResult)> done) override {
        if (done) done({});
    }
    void removeBuildFiles(std::function<void(project::CleanupResult)> done) override {
        if (done) done({});
    }
    void clearAppCache(std::function<void(project::CleanupResult)> done) override {
        if (done) done({});
    }
};

void write(const fs::path& p, std::string_view s) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << s;
}

struct Fixture {
    core::EventQueue q;
    FakeProject p;
    fs::path src;
    bool ready = false;
    explicit Fixture(const std::string& flags) {
        const auto cl = core::findOnPath(core::currentEnvironment(), L"cl.exe");
        if (cl.empty()) {
            MESSAGE("cl.exe が PATH に無いので飛ばします");
            return;
        }
        p.dir = fs::temp_directory_path() / (L"cpp-editor-asm-" + std::to_wstring(GetCurrentProcessId())) / L"空白 と日本語";
        fs::remove_all(p.dir);
        SetEnvironmentVariableW(L"CPP_EDITOR_DATA", (p.dir / L"data").c_str());
        src = p.dir / L"src" / L"a.cpp";
        write(src, "#include \"a.h\"\nint twice(int v) {\n    return v * 2 + fromHeader(v);\n}\n");
        write(p.dir / L"src/a.h", "#pragma once\ninline int fromHeader(int v) { return v / 7; }\nint twice(int v);\n");
        p.cc = p.dir / L"b";
        auto esc = [](std::string s) {
            std::string r;
            for (char c : s) {
                if (c == '\\' || c == '"') r += '\\';
                r += c;
            }
            return r;
        };
        write(p.cc / L"compile_commands.json",
              "[{\"directory\":\"" + esc(core::pathUtf8(p.cc)) + "\",\"command\":\"" +
                  esc("\"" + core::pathUtf8(cl) + "\" /nologo /TP " + flags +
                      " /FoCMakeFiles\\a.obj /FdCMakeFiles\\ /FS -c \"" + core::pathUtf8(src) + "\"") +
                  "\",\"file\":\"" + esc(core::pathUtf8(src)) + "\"}]");
        ready = true;
    }
    asmview::Result run(const fs::path& file) {
        asmview::Generator g(p, q.poster());
        std::optional<asmview::Result> r;
        g.generate(file, [&](asmview::Result x) { r = std::move(x); });
        REQUIRE(q.runUntil([&] { return r.has_value(); }, 60s));
        return *r;
    }
};

}  // namespace

TEST_CASE("生成できて、元のビルドフォルダを変えない") {
    Fixture f("/EHsc /O2 /Ob2 /DNDEBUG /Zi -MD /utf-8 /W4 /showIncludes");
    if (!f.ready) return;
    const auto r = f.run(f.src);
    INFO(r.message);
    REQUIRE(r.ok);
    CHECK(!r.ltoRemoved);
    CHECK(std::any_of(r.lines.begin(), r.lines.end(), [](const auto& l) { return l.isFunction && l.text.starts_with("twice(int)"); }));
    CHECK(std::any_of(r.lines.begin(), r.lines.end(), [](const auto& l) { return l.sourceLine == 3; }));
    int count = 0;
    for ([[maybe_unused]] const auto& e : fs::recursive_directory_iterator(f.p.cc)) ++count;
    CHECK(count == 1);  // compile_commands.json だけ

    const auto h = f.run(f.p.dir / L"src/a.h");  // ヘッダは a.cpp の項目を借り、行はヘッダの側で返す
    REQUIRE(h.ok);
    CHECK(std::any_of(h.lines.begin(), h.lines.end(), [](const auto& l) { return l.sourceLine == 2; }));
}

TEST_CASE("/GL は外して、そのことを知らせる") {
    Fixture f("/EHsc /O2 /GL /utf-8");
    if (!f.ready) return;
    const auto r = f.run(f.src);
    INFO(r.message);
    REQUIRE(r.ok);
    CHECK(r.ltoRemoved);
    CHECK(!r.lines.empty());
}

TEST_CASE("コンパイルエラーは errors に入る") {
    Fixture f("/EHsc /O2 /utf-8");
    if (!f.ready) return;
    write(f.src, "int f() {\n    return nope;\n}\n");
    const auto r = f.run(f.src);
    CHECK(!r.ok);
    CHECK(!r.message.empty());
    REQUIRE(!r.errors.empty());
    CHECK(r.errors[0].code == "C2065");
    CHECK(r.errors[0].line == 2);
    CHECK(core::samePath(r.errors[0].file, f.src));
}

TEST_CASE("対応できないときは理由を返す") {
    Fixture f("/O2");
    if (!f.ready) return;
    CHECK(!f.run(L"S:\\どこにもない\\x.cpp").message.empty());
    f.p.cfg.toolchain = project::Toolchain::Emscripten;
    auto r = f.run(f.src);
    CHECK(!r.ok);
    CHECK(r.message.find("WebAssembly") != std::string::npos);
    f.p.cfg.toolchain = project::Toolchain::Msvc;
    f.p.cc.clear();  // Release の構成に失敗
    r = f.run(f.src);
    CHECK(!r.ok);
    CHECK(!r.message.empty());
}

TEST_CASE("続けて呼ぶと古い方は捨て、破棄後は呼ばれない") {
    Fixture f("/EHsc /O2 /utf-8");
    if (!f.ready) return;
    int first = 0, second = 0, third = 0;
    {
        asmview::Generator g(f.p, f.q.poster());
        g.generate(f.src, [&](asmview::Result) { ++first; });
        g.generate(f.src, [&](asmview::Result r) { second += r.ok ? 1 : 100; });
        REQUIRE(f.q.runUntil([&] { return second != 0; }, 60s));
        CHECK(first == 0);
        CHECK(second == 1);
        g.generate(f.src, [&](asmview::Result) { ++third; });
    }
    f.q.runUntil([] { return false; }, 1500ms);
    CHECK(third == 0);
}
