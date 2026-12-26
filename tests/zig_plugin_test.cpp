// 同梱プラグイン zig の単体テスト。定義 (plugins/zig/plugin.json) の読み込みと、対象の一覧 (plugins/zig/zig_targets.h)
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "app/plugin_manifest.cpp"
#include "app/plugin_targets.cpp"
#include "app/project_template.cpp"
#include "editor/file_text.cpp"

#include "../plugins/zig/zig_targets.h"

using namespace app;
namespace fs = std::filesystem;

namespace {

fs::path manifestPath() { return fs::path(__FILE__).parent_path().parent_path() / L"plugins" / L"zig" / L"plugin.json"; }

struct TempDir {
    fs::path path = fs::temp_directory_path() / (L"presto_zig_test_" + std::to_wstring(GetCurrentProcessId()));
    TempDir() { clear(), fs::create_directories(path); }
    ~TempDir() { clear(); }
    void clear() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    void write(const fs::path& rel, const std::string& text) const { std::ofstream(path / rel, std::ios::binary) << text; }
    std::vector<PluginTarget> targets() const {
        Expand e;
        e.plugin = L"C:/p";
        e.folder = path;
        std::vector<std::string> errors;
        auto r = parseTargets(json::parse(zig_targets::list(path)), "zig", e, &errors);
        CHECK(errors.empty());
        return r;
    }
};

std::vector<std::string> names(const std::vector<PluginTarget>& list) {
    std::vector<std::string> out;
    for (const auto& t : list) out.push_back(t.name);
    return out;
}

}  // namespace

TEST_CASE("同梱プラグイン zig の定義") {
    project::Problem prob;
    const auto m = loadPluginManifest(manifestPath(), &prob);
    REQUIRE_MESSAGE(m.has_value(), prob.title);
    CHECK(m->name == "zig");
    REQUIRE(m->languages.size() == 1);
    CHECK(m->languages[0].id == "zig");
    CHECK(m->languages[0].extensions == std::vector<std::wstring>{L".zig", L".zon"});
    REQUIRE(m->languageServers.size() == 1);
    CHECK(m->languageServers[0].command == std::vector<std::string>{"{plugin}/bin/zig-launch.exe", "--run", "{plugin}/bin/zls.exe"});
    REQUIRE(m->debuggers.size() == 1);
    CHECK(m->debuggers[0].tcp);
    CHECK(m->debuggers[0].command[0] == "{plugin}/../../tools/codelldb/extension/adapter/codelldb.exe");  // 本体が同梱するもの
    REQUIRE(m->targets.has_value());
    CHECK(m->targets->when == std::vector<std::string>{"build.zig", "main.zig"});
}

TEST_CASE("build.zig からステップと exe の名前を拾う") {
    const auto b = zig_targets::parseBuild(R"(
pub fn build(b: *std.Build) void {
    // const old = b.step("old", "commented out");
    const url = "https://example.com"; const s = b.step("docs", "after a string with slashes");
    const lib = b.addLibrary(.{ .name = "mylib" });
    const exe = b.addExecutable(.{
        .name = "my app",
        .root_module = b.createModule(.{ .imports = &.{ .{ .name = "x", .module = mod } } }),
    });
    const run_step = b.step("run", "Run the app");
    const again = b.step("run", "same name");
    const t = b.step(
        "test",
        "Run tests",
    );
    const dynamic = b.step(name, "not a literal");
})");
    CHECK(b.steps == std::vector<std::string>{"docs", "run", "test"});
    CHECK(b.exe == "my app");
    CHECK(zig_targets::parseBuild("const e = b.addExecutable(.{ .name = name });").exe.empty());
    CHECK(zig_targets::parseBuild("").steps.empty());
}

TEST_CASE("対象: build.zig、main.zig、どちらもない") {
    TempDir t;
    CHECK(t.targets().empty());
    t.write(L"main.zig", "");
    CHECK(names(t.targets()) == std::vector<std::string>{"zig run main.zig", "zig test main.zig", "zig build-exe main.zig"});
    CHECK(std::ranges::count(t.targets()[2].command, L"-gdwarf32") == 1);  // 変数を見るため
    t.write(L"build.zig", "const e = b.addExecutable(.{ .name = \"app\" }); _ = b.step(\"run\", \"\"); _ = b.step(\"test\", \"\");");
    const auto list = t.targets();
    CHECK(names(list) == std::vector<std::string>{"zig build", "zig build run", "zig build test"});
    CHECK(list[0].kind == "build");
    CHECK(list[1].kind == "run");
    CHECK(core::samePath(core::pathFromUtf8(list[1].debug["program"].str()), t.path / L"zig-out/bin/app.exe"));
    CHECK(list[2].debug.isNull());

    const auto d = matchProblem("src\\main.zig:5:2: error: expected type 'u8', found 'i32'", list[0].problems, t.path);
    REQUIRE(d);
    CHECK(core::samePath(d->file, t.path / L"src/main.zig"));
    CHECK(d->line == 5);
    CHECK(d->severity == project::Severity::Error);
    CHECK(d->message == "expected type 'u8', found 'i32'");
    CHECK_FALSE(matchProblem("    main: bad.zig:2:26", list[0].problems, t.path));
}
