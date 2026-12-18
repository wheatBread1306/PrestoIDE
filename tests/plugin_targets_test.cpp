#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include <cwctype>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "app/plugin_targets.cpp"
#include "core/files.h"
#include "rpc/framing.h"

namespace fs = std::filesystem;

namespace {

struct TempDir {
    fs::path path;
    explicit TempDir(const wchar_t* tag) {
        path = fs::temp_directory_path() / (std::wstring(L"presto_targets_test_") + tag + L"_" + std::to_wstring(GetCurrentProcessId()));
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path, ec);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

std::wstring lowerW(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

}  // namespace

TEST_CASE("expandArg: 全部の記号を置き換える") {
    app::Expand e;
    e.plugin = L"C:/plugins/web";
    e.folder = L"D:/work/site";
    e.file = L"D:/work/site/src/a.ts";
    e.port = 9229;

    CHECK(app::expandArg("{plugin}/targets.mjs", e) == L"C:\\plugins\\web/targets.mjs");
    CHECK(app::expandArg("{folder}", e) == L"D:\\work\\site");
    CHECK(app::expandArg("{file}", e) == L"D:\\work\\site\\src\\a.ts");
    CHECK(app::expandArg("{node}", e) == L"{node}");  // 本体は言語の実行環境を知らない。記号ではない
    CHECK(app::expandArg("--port={port}", e) == L"--port=9229");
}

TEST_CASE("expandJson: 入れ子の配列とオブジェクトを置き換える") {
    app::Expand e;
    e.plugin = L"C:/plugins/js";
    e.folder = L"D:/work/app";
    e.file = L"D:/work/app/app.js";
    e.port = 9229;

    const json::Value in = json::parse(R"json({
        "type": "pwa-node",
        "program": "{file}",
        "cwd": "{folder}",
        "port": 123,
        "flag": true,
        "empty": null,
        "args": ["--plugin={plugin}", "{plugin}/bin/x.exe", { "portStr": "{port}" }],
        "env": { "ROOT": "{folder}", "ARR": ["{file}", 42] }
    })json");

    const json::Value out = app::expandJson(in, e);
    CHECK(out["type"].str() == "pwa-node");
    CHECK(out["program"].str() == "D:\\work\\app\\app.js");
    CHECK(out["cwd"].str() == "D:\\work\\app");
    CHECK(out["port"].integer() == 123);
    CHECK(out["flag"].truthy() == true);
    CHECK(out["empty"].isNull());
    REQUIRE(out["args"].isArray());
    REQUIRE(out["args"].array.size() == 3);
    CHECK(out["args"].array[0].str() == "--plugin=C:\\plugins\\js");
    CHECK(out["args"].array[1].str() == "C:\\plugins\\js/bin/x.exe");
    CHECK(out["args"].array[2]["portStr"].str() == "9229");
    CHECK(out["env"]["ROOT"].str() == "D:\\work\\app");
    REQUIRE(out["env"]["ARR"].isArray());
    CHECK(out["env"]["ARR"].array[0].str() == "D:\\work\\app\\app.js");
    CHECK(out["env"]["ARR"].array[1].integer() == 42);
}

TEST_CASE("resolveProgram: cmd と無い名前") {
    const core::Environment env = core::currentEnvironment();
    const fs::path cmd = app::resolveProgram(L"cmd", env);
    CHECK(lowerW(cmd.wstring()) == L"c:\\windows\\system32\\cmd.exe");
    CHECK(app::resolveProgram(L"definitely_missing_presto_program_12345", env).empty());
}

TEST_CASE("parseTargets: 正しい要素・不明な kind・不正な正規表現") {
    app::Expand e;
    e.folder = L"D:\\work\\site";

    const json::Value arr = json::parse(R"json([
        {
            "name": "dev",
            "kind": "serve",
            "command": ["{folder}/bin/dev.cmd", "--port"],
            "url": "Local:\\s+(https?://\\S+)"
        },
        {
            "name": "mystery",
            "kind": "custom",
            "command": ["cmd"],
            "problems": [
                { "regex": "[unclosed", "file": 1 }
            ]
        }
    ])json");

    std::vector<std::string> errors;
    const auto targets = app::parseTargets(arr, "web", e, &errors);
    REQUIRE(targets.size() == 2);
    CHECK(targets[0].id() == "plugin:web/dev");
    CHECK(targets[0].kind == "serve");
    CHECK(targets[0].cwd == fs::path(L"D:\\work\\site"));
    REQUIRE(targets[0].command.size() == 2);
    CHECK(targets[0].command[0] == L"D:\\work\\site/bin/dev.cmd");
    CHECK(targets[0].url == "Local:\\s+(https?://\\S+)");

    CHECK(targets[1].id() == "plugin:web/mystery");
    CHECK(targets[1].kind == "run");
    CHECK(targets[1].problems.empty());
    CHECK(errors.size() == 1);
}

TEST_CASE("matchProblem: TypeScript 風のエラーを診断にする") {
    const fs::path folder = L"D:\\work\\site";
    const std::vector<app::ProblemPattern> patterns = {
        {R"(^(.+?):(\d+):(\d+) - (error|warning) (.*)$)", 1, 2, 3, 4, 5},
    };
    const auto d = app::matchProblem("src/a.ts:3:5 - error TS2322: Type 'x' is not assignable", patterns, folder);
    REQUIRE(d.has_value());
    CHECK(core::samePath(d->file, folder / L"src" / L"a.ts"));
    CHECK(d->line == 3);
    CHECK(d->col == 5);
    CHECK(d->severity == project::Severity::Error);
    CHECK(d->message == "TS2322: Type 'x' is not assignable");
}

TEST_CASE("matchUrl: 最初の括弧の中身を返す") {
    const auto u = app::matchUrl("  \xe2\x94\x83 Local    http://localhost:4321/", R"(Local\s+(https?://\S+))");
    REQUIRE(u.has_value());
    CHECK(*u == "http://localhost:4321/");
    CHECK_FALSE(app::matchUrl("no url here", R"(Local\s+(https?://\S+))").has_value());
}

TEST_CASE("listTargets: 枠付きの JSON-RPC 応答を読む") {
    TempDir tmp(L"list");
    const fs::path respPath = tmp.path / L"resp.txt";
    const std::string body = R"({"jsonrpc":"2.0","id":1,"result":[{"name":"x","kind":"run","command":["cmd"]}]})";
    REQUIRE(core::writeFileAtomic(respPath, rpc::encodeFrame(body)));

    const core::Environment env = core::currentEnvironment();
    const fs::path cmd = app::resolveProgram(L"cmd", env);
    REQUIRE_FALSE(cmd.empty());

    const app::ListResult res = app::listTargets(cmd, {L"/d", L"/c", L"type", respPath.wstring()}, tmp.path, env);
    INFO(res.error);
    REQUIRE(res.ok);
    REQUIRE(res.result.isArray());
    CHECK(res.result.array.size() == 1);
    CHECK(res.result.array[0]["name"].str() == "x");
}

TEST_CASE("matchUrl は空白や罫線の手前で切る") {
    CHECK(app::matchUrl("Local    http://localhost:4321/\n\xE2\x94\x83", R"(Local\S*\s+(https?://\S+))") == std::optional<std::string>("http://localhost:4321/"));
    CHECK(app::matchUrl("Local http://localhost:5173/ \xE2\x94\x83", R"(Local\S*\s+(https?://[\s\S]+))") == std::optional<std::string>("http://localhost:5173/"));
}

TEST_CASE("matchProblem: 内容のない場所の行は、プラグインの指定どおり前の行から取る") {
    app::ProblemPattern pat;
    pat.regex = R"(^\s*(\S+\.astro):(\d+):(\d+)\s*$)";
    pat.file = 1;
    pat.line = 2;
    pat.col = 3;
    const std::vector<std::string> lines = {"[CompilerError] Unexpected token", "  Location:", "    src/a.astro:2:10"};
    const auto before = [&](int back) -> std::optional<std::string> {
        if (back > 2) return std::nullopt;
        return lines[static_cast<size_t>(2 - back)];
    };
    // 指定がなければ、合った行そのもの
    auto d = app::matchProblem(lines[2], {pat}, "C:/p", before);
    REQUIRE(d);
    CHECK(d->message == lines[2]);
    // 5 行前まで、「Location:」を飛ばして遡る
    pat.messageBefore = 5;
    pat.messageSkip = "^Location:$";
    d = app::matchProblem(lines[2], {pat}, "C:/p", before);
    REQUIRE(d);
    CHECK(d->message == "[CompilerError] Unexpected token");
    CHECK(d->line == 2);
    // 遡っても見つからなければ「エラー」
    pat.messageSkip = "^(Location:|\\[CompilerError\\].*)$";
    d = app::matchProblem(lines[2], {pat}, "C:/p", before);
    REQUIRE(d);
    CHECK(d->message == "エラー");
}

TEST_CASE("whenExists / whenMatches: 最後の名前に * と ? を使える") {
    TempDir dir(L"when");
    const auto touch = [&](const fs::path& rel) {
        fs::create_directories((dir.path / rel).parent_path());
        std::ofstream(dir.path / rel).put('x');
    };
    touch(L"App.csproj");
    touch(L"src/pyproject.toml");

    CHECK(app::whenExists(dir.path, "App.csproj"));
    CHECK(app::whenExists(dir.path, "*.csproj"));
    CHECK(app::whenExists(dir.path, "*.CSPROJ"));
    CHECK(app::whenExists(dir.path, "A?p.csproj"));
    CHECK(app::whenExists(dir.path, "src/*.toml"));
    CHECK_FALSE(app::whenExists(dir.path, "*.sln"));
    CHECK_FALSE(app::whenExists(dir.path, "nodir/*.toml"));
    CHECK_FALSE(app::whenExists(dir.path, "*.toml"));  // フォルダー直下だけ。src の中は見ない

    CHECK(app::whenMatches(dir.path, "*.csproj", dir.path / L"Other.csproj"));
    CHECK_FALSE(app::whenMatches(dir.path, "*.csproj", dir.path / L"Other.sln"));
    CHECK_FALSE(app::whenMatches(dir.path, "*.csproj", dir.path / L"src" / L"Other.csproj"));
    CHECK(app::whenMatches(dir.path, "package.json", dir.path / L"package.json"));
    CHECK_FALSE(app::whenMatches(dir.path, "package.json", dir.path / L"other.json"));
}
