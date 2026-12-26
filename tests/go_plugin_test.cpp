// 同梱プラグイン go の単体テスト。定義 (plugins/go/plugin.json) の読み込みと、対象の一覧 (plugins/go/go_targets.h)
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "app/plugin_manifest.cpp"
#include "app/plugin_targets.cpp"
#include "app/project_template.cpp"
#include "editor/file_text.cpp"

#include "../plugins/go/go_targets.h"

using namespace app;
namespace fs = std::filesystem;

namespace {

fs::path manifestPath() { return fs::path(__FILE__).parent_path().parent_path() / L"plugins" / L"go" / L"plugin.json"; }

struct TempDir {
    fs::path path = fs::temp_directory_path() / (L"presto_go_test_" + std::to_wstring(GetCurrentProcessId()));
    TempDir() { clear(), fs::create_directories(path); }
    ~TempDir() { clear(); }
    void clear() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    void write(const fs::path& rel, const std::string& text) const {
        fs::create_directories((path / rel).parent_path());
        std::ofstream(path / rel, std::ios::binary) << text;
    }
};

}  // namespace

TEST_CASE("同梱プラグイン go の定義") {
    project::Problem prob;
    const auto m = loadPluginManifest(manifestPath(), &prob);
    REQUIRE_MESSAGE(m.has_value(), prob.title);
    CHECK(m->name == "go");

    REQUIRE(m->languages.size() == 1);
    CHECK(m->languages[0].id == "go");
    CHECK(m->languages[0].kind == editor::Language::Cpp);
    REQUIRE(m->languages[0].keywords.size() == 1);
    const std::string words = " " + m->languages[0].keywords[0] + " ";
    for (const char* w : {"func", "defer", "chan", "nil", "string", "append", "fallthrough"}) CHECK_MESSAGE(words.find(" " + std::string(w) + " ") != std::string::npos, w);

    REQUIRE(m->languageServers.size() == 1);
    CHECK(m->languageServers[0].command == std::vector<std::string>{"{plugin}/bin/go-launch.exe", "--run", "{plugin}/bin/gopls.exe"});
    REQUIRE(m->debuggers.size() == 1);
    CHECK(m->debuggers[0].type == "go");
    CHECK(m->debuggers[0].tcp);  // dlv dap は標準入出力では話さない
    CHECK(m->debuggers[0].launch["program"].str() == "{file}/..");  // ファイルではなくパッケージのフォルダー (複数のファイルに分かれていてもよい)
    REQUIRE(m->targets.has_value());
    CHECK(m->targets->when == std::vector<std::string>{"go.mod"});

    editor::setPluginLanguages(m->languages);
    CHECK(editor::languageIdOf(fs::path(L"cmd/a.go")) == "go");
    editor::setPluginLanguages({});
}

TEST_CASE("package main の見分け") {
    using go_targets::isMainSource;
    CHECK(isMainSource("package main\n"));
    CHECK(isMainSource("\xEF\xBB\xBF// Copyright\r\n\r\n/* package x */\r\npackage main // entry\r\n"));
    CHECK(isMainSource("//go:build windows\n\npackage main\n"));
    CHECK_FALSE(isMainSource("//go:build ignore\n\npackage main\n"));
    CHECK_FALSE(isMainSource("// package main\npackage lib\n"));
    CHECK_FALSE(isMainSource("package mainly\n"));
    CHECK_FALSE(isMainSource(""));
}

TEST_CASE("対象: go.mod がなければ空、main パッケージごとに go run") {
    TempDir t;
    CHECK(go_targets::list(t.path) == "[]");
    t.write(L"go.mod", "module demo\n");
    t.write(L"main.go", "package main\n");
    t.write(L"lib/lib.go", "package lib\n");
    t.write(L"cmd/tool/tool.go", "package main\n");
    t.write(L"cmd/only_test/a_test.go", "package main\n");
    t.write(L"testdata/x/x.go", "package main\n");
    t.write(L"_old/x.go", "package main\n");
    t.write(L"other/go.mod", "module other\n");
    t.write(L"other/x.go", "package main\n");
    CHECK(go_targets::mainPackages(t.path) == std::vector<fs::path>{L"", L"cmd/tool"});

    std::vector<std::string> errors;
    Expand e;
    e.plugin = L"C:/p";
    e.folder = t.path;
    const auto list = parseTargets(json::parse(go_targets::list(t.path)), "go", e, &errors);
    CHECK(errors.empty());
    std::vector<std::string> names;
    for (const auto& x : list) names.push_back(x.name);
    CHECK(names == std::vector<std::string>{"go build", "go run .", "go run ./cmd/tool", "go test", "go vet"});
    CHECK(list[2].debug["type"].str() == "go");
    CHECK(core::samePath(core::pathFromUtf8(list[2].debug["program"].str()), t.path / L"cmd/tool"));
}

TEST_CASE("go の出力から場所を読む") {
    TempDir t;
    t.write(L"go.mod", "module demo\n");
    Expand e;
    e.folder = t.path;
    const auto problems = parseTargets(json::parse(go_targets::list(t.path)), "go", e)[0].problems;
    const auto build = matchProblem(".\\cmd\\a.go:5:2: undefined: x", problems, t.path);
    REQUIRE(build);
    CHECK(core::samePath(build->file, t.path / L"cmd/a.go"));
    CHECK(build->line == 5);
    CHECK(build->col == 2);
    CHECK(build->message == "undefined: x");
    const auto vet = matchProblem("vet: .\\a.go:3:1: bad", problems, t.path);
    REQUIRE(vet);
    CHECK(core::samePath(vet->file, t.path / L"a.go"));
    const auto test = matchProblem("    C:/w/a_test.go:10: got 1, want 2", problems, t.path);
    REQUIRE(test);
    CHECK(core::samePath(test->file, L"C:/w/a_test.go"));
    CHECK(test->line == 10);
    CHECK(test->message == "got 1, want 2");
    CHECK_FALSE(matchProblem("ok  \tdemo\t0.2s", problems, t.path));
}
