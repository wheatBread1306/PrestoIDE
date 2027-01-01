#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include <filesystem>
#include <string>
#include <tuple>
#include <vector>

#include "../sdk/presto_plugin.h"
#include "app/plugin_manifest.cpp"
#include "app/project_template.cpp"
#include "core/files.h"
#include "editor/file_text.cpp"

namespace fs = std::filesystem;

namespace {

struct TempDir {
    fs::path path;
    explicit TempDir(const wchar_t* tag) {
        path = fs::temp_directory_path() / (std::wstring(L"presto_plugin_test_") + tag + L"_" + std::to_wstring(GetCurrentProcessId()));
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path, ec);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void writeText(const fs::path& p, std::string_view s) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    REQUIRE(core::writeFileAtomic(p, s));
}

}  // namespace

TEST_CASE("pluginCommandId / pluginCommandTitle") {
    CHECK(app::pluginCommandId("hello", "show") == "plugin.hello.show");
    CHECK(app::pluginCommandTitle("Hello プラグイン", "Hello を表示") == "Hello プラグイン: Hello を表示");
}

TEST_CASE("loadPluginManifest: 正常・相対パス・絶対パス") {
    TempDir tmp(L"valid");
    const fs::path dir = tmp.path / L"hello";
    const fs::path relExe = dir / L"bin" / L"plugin-hello.exe";
    writeText(relExe, "MZ");

    const fs::path manifestPath = dir / L"plugin.json";
    writeText(manifestPath, R"({
        "name": "hello",
        "title": "Hello プラグイン",
        "exe": "bin/plugin-hello.exe",
        "args": ["--mode", "test"],
        "commands": [
            { "id": "show", "title": "Hello を表示" },
            { "id": "refresh", "title": "Hello を更新" }
        ]
    })");

    project::Problem prob;
    const auto m = app::loadPluginManifest(manifestPath, &prob);
    REQUIRE(m.has_value());
    CHECK(m->name == "hello");
    CHECK(m->title == "Hello プラグイン");
    CHECK(core::samePath(m->exe, relExe));
    REQUIRE(m->args.size() == 2);
    CHECK(m->args[0] == L"--mode");
    CHECK(m->args[1] == L"test");
    REQUIRE(m->commands.size() == 2);
    CHECK(m->commands[0].id == "show");
    CHECK(m->commands[1].id == "refresh");

    // 絶対パスでも読める
    const fs::path absDir = tmp.path / L"abs";
    const fs::path absManifest = absDir / L"plugin.json";
    std::string absExeUtf8 = core::pathUtf8(relExe);
    std::string escaped;
    for (char ch : absExeUtf8) {
        if (ch == '\\') escaped += "\\\\";
        else escaped.push_back(ch);
    }
    writeText(absManifest,
              "{\"name\":\"abs\",\"title\":\"Abs\",\"exe\":\"" + escaped +
                  "\",\"commands\":[{\"id\":\"run\",\"title\":\"Run\"}]}");
    const auto mAbs = app::loadPluginManifest(absManifest, &prob);
    REQUIRE(mAbs.has_value());
    CHECK(core::samePath(mAbs->exe, relExe));
}

TEST_CASE("loadPluginManifest: 異常系 (壊れた JSON、足りない項目、exe なし、コマンド重複)") {
    TempDir tmp(L"invalid");
    const fs::path dummyExe = tmp.path / L"dummy.exe";
    writeText(dummyExe, "MZ");

    SUBCASE("壊れた JSON") {
        const fs::path p = tmp.path / L"broken" / L"plugin.json";
        writeText(p, "{ not valid json");
        project::Problem prob;
        CHECK_FALSE(app::loadPluginManifest(p, &prob).has_value());
        CHECK_FALSE(prob.title.empty());
        CHECK_FALSE(prob.fix.empty());
    }

    SUBCASE("足りない項目 (name なし)") {
        const fs::path p = tmp.path / L"noname" / L"plugin.json";
        writeText(p, R"({"title":"X","exe":"../dummy.exe","commands":[{"id":"a","title":"A"}]})");
        project::Problem prob;
        CHECK_FALSE(app::loadPluginManifest(p, &prob).has_value());
        CHECK_FALSE(prob.title.empty());
    }

    SUBCASE("足りない項目 (commands なし)") {
        const fs::path p = tmp.path / L"nocmds" / L"plugin.json";
        writeText(p, R"({"name":"x","title":"X","exe":"../dummy.exe"})");
        project::Problem prob;
        CHECK_FALSE(app::loadPluginManifest(p, &prob).has_value());
        CHECK_FALSE(prob.title.empty());
    }

    SUBCASE("exe がない") {
        const fs::path p = tmp.path / L"noexe" / L"plugin.json";
        writeText(p, R"({"name":"x","title":"X","exe":"bin/missing.exe","commands":[{"id":"a","title":"A"}]})");
        project::Problem prob;
        CHECK_FALSE(app::loadPluginManifest(p, &prob).has_value());
        CHECK_FALSE(prob.detail.empty());
    }

    SUBCASE("コマンド id の重複") {
        const fs::path p = tmp.path / L"dup" / L"plugin.json";
        writeText(p,
                  R"({"name":"x","title":"X","exe":"../dummy.exe","commands":[{"id":"show","title":"A"},{"id":"show","title":"B"}]})");
        project::Problem prob;
        CHECK_FALSE(app::loadPluginManifest(p, &prob).has_value());
        CHECK_FALSE(prob.title.empty());
    }
}

TEST_CASE("loadPlugins: 正常と壊れた定義が混在しても正常なプラグインは読める") {
    TempDir tmp(L"mixed");
    const fs::path okDir = tmp.path / L"good";
    writeText(okDir / L"bin" / L"p.exe", "MZ");
    writeText(okDir / L"plugin.json",
              R"({"name":"good","title":"Good","exe":"bin/p.exe","commands":[{"id":"show","title":"Show"}]})");

    const fs::path badDir = tmp.path / L"bad";
    writeText(badDir / L"plugin.json", "{ broken");

    const auto res = app::loadPlugins(tmp.path);
    REQUIRE(res.plugins.size() == 1);
    CHECK(res.plugins[0].name == "good");
    REQUIRE(res.problems.size() == 1);
}

TEST_CASE("loadPlugins: 利用者の置き場と同梱の置き場の優先順位") {
    TempDir tmp(L"bundled");
    const fs::path userDir = tmp.path / L"user";
    const fs::path bundledDir = tmp.path / L"bundled";

    auto addPlugin = [](const fs::path& root, const wchar_t* folder, std::string_view name, std::string_view title) {
        const fs::path dir = root / folder;
        writeText(dir / L"bin" / L"p.exe", "MZ");
        writeText(dir / L"plugin.json",
                  std::string("{\"name\":\"") + std::string(name) + "\",\"title\":\"" + std::string(title) +
                      "\",\"exe\":\"bin/p.exe\",\"commands\":[{\"id\":\"show\",\"title\":\"Show\"}]}");
    };

    addPlugin(userDir, L"shared", "shared", "User Shared");
    addPlugin(userDir, L"user_only", "user_only", "User Only");
    addPlugin(bundledDir, L"shared", "shared", "Bundled Shared");
    addPlugin(bundledDir, L"bundled_only", "bundled_only", "Bundled Only");

    const auto res = app::loadPlugins(userDir, bundledDir);
    CHECK(res.problems.empty());
    REQUIRE(res.plugins.size() == 3);

    const app::PluginManifest* shared = nullptr;
    const app::PluginManifest* userOnly = nullptr;
    const app::PluginManifest* bundledOnly = nullptr;
    for (const auto& m : res.plugins) {
        if (m.name == "shared") shared = &m;
        else if (m.name == "user_only") userOnly = &m;
        else if (m.name == "bundled_only") bundledOnly = &m;
    }
    REQUIRE(shared != nullptr);
    CHECK(shared->title == "User Shared");
    CHECK(core::samePath(shared->dir, userDir / L"shared"));
    CHECK(userOnly != nullptr);
    CHECK(bundledOnly != nullptr);

    // 同梱フォルダーが無いときは利用者側だけ読む
    const auto resNoBundled = app::loadPlugins(userDir, tmp.path / L"missing_bundled");
    CHECK(resNoBundled.problems.empty());
    REQUIRE(resNoBundled.plugins.size() == 2);
}

TEST_CASE("sdk/presto_plugin.h: JSON の読み書き") {
    presto::Json obj = presto::Json::makeObject()
                           .set("name", "hello")
                           .set("count", 42)
                           .set("ok", true)
                           .set("nil", nullptr)
                           .set("arr", presto::Json::makeArray().push(1).push("two\n\"quoted\""));
    const std::string dumped = presto::dumpJson(obj);

    presto::Json parsed;
    REQUIRE(presto::parseJson(dumped, parsed));
    CHECK(parsed.isObject());
    CHECK(parsed["name"].asString() == "hello");
    CHECK(parsed["count"].asInt64() == 42);
    CHECK(parsed["ok"].asBool() == true);
    CHECK(parsed["nil"].isNull());
    REQUIRE(parsed["arr"].isArray());
    REQUIRE(parsed["arr"].array.size() == 2);
    CHECK(parsed["arr"].array[0].asInt64() == 1);
    CHECK(parsed["arr"].array[1].asString() == "two\n\"quoted\"");

    // \uXXXX エスケープと異常 JSON
    presto::Json unicode;
    REQUIRE(presto::parseJson(R"({"s":"\u3042"})", unicode));
    CHECK(unicode["s"].asString() == "あ");

    presto::Json bad;
    CHECK_FALSE(presto::parseJson("{bad}", bad));
}

TEST_CASE("sdk/presto_plugin.h: 1 行 1 メッセージの JSON-RPC 分割") {
    std::string buf;
    std::vector<std::string> lines;
    const auto collect = [&](std::string_view ln) { lines.emplace_back(ln); };

    presto::splitJsonRpcLines(buf, "{\"jsonrpc\":\"2.0\",\"id\":1}\r\n{\"jsonrpc\":", collect);
    REQUIRE(lines.size() == 1);
    CHECK(lines[0] == "{\"jsonrpc\":\"2.0\",\"id\":1}");

    presto::splitJsonRpcLines(buf, "\"2.0\",\"method\":\"presto/command\"}\n\n", collect);
    REQUIRE(lines.size() == 2);
    CHECK(lines[1] == "{\"jsonrpc\":\"2.0\",\"method\":\"presto/command\"}");
    CHECK(buf.empty());
}

TEST_CASE("loadPluginManifest / loadPlugins: languages の読み込み・検証・重なり") {
    TempDir tmp(L"langs");

    SUBCASE("exe なしで languages だけのプラグインが読める") {
        const fs::path p = tmp.path / L"web" / L"plugin.json";
        writeText(p, R"({
            "name": "web",
            "title": "Web",
            "languages": [{
                "id": "mdx",
                "extensions": [".MDX", ".mdx"],
                "lexer": "markdown",
                "keywords": ["import export"],
                "properties": { "fold": "1" }
            }]
        })");
        project::Problem prob;
        const auto m = app::loadPluginManifest(p, &prob);
        REQUIRE(m.has_value());
        CHECK(m->exe.empty());
        CHECK(m->commands.empty());
        REQUIRE(m->languages.size() == 1);
        CHECK(m->languages[0].id == "mdx");
        CHECK(m->languages[0].kind == editor::Language::Markdown);
        REQUIRE(m->languages[0].extensions.size() == 2);
        CHECK(m->languages[0].extensions[0] == L".mdx");
        REQUIRE(m->languages[0].keywords.size() == 1);
        CHECK(m->languages[0].keywords[0] == "import export");
        REQUIRE(m->languages[0].properties.size() == 1);
        CHECK(m->languages[0].properties[0].first == "fold");
        CHECK(m->languages[0].properties[0].second == "1");
    }

    SUBCASE("不正な lexer 名で問題が出る") {
        const fs::path p = tmp.path / L"bad_lexer" / L"plugin.json";
        writeText(p, R"({
            "name": "bad",
            "title": "Bad",
            "languages": [{
                "id": "foo",
                "extensions": [".foo"],
                "lexer": "unknown_lexer"
            }]
        })");
        project::Problem prob;
        CHECK_FALSE(app::loadPluginManifest(p, &prob).has_value());
        CHECK_FALSE(prob.title.empty());
        CHECK_FALSE(prob.fix.empty());
    }

    SUBCASE("2 つのプラグインが同じ拡張子を宣言すると後のものから外れて問題が 1 件出る") {
        const fs::path root = tmp.path / L"overlap";
        writeText(root / L"alpha" / L"plugin.json", R"({
            "name": "alpha",
            "title": "Alpha",
            "languages": [{ "id": "alpha-lang", "extensions": [".xyz"], "lexer": "props" }]
        })");
        writeText(root / L"beta" / L"plugin.json", R"({
            "name": "beta",
            "title": "Beta",
            "languages": [{ "id": "beta-lang", "extensions": [".xyz", ".abc"], "lexer": "html" }]
        })");

        const auto res = app::loadPlugins(root);
        REQUIRE(res.plugins.size() == 2);
        CHECK(res.plugins[0].name == "alpha");
        REQUIRE(res.plugins[0].languages[0].extensions.size() == 1);
        CHECK(res.plugins[0].languages[0].extensions[0] == L".xyz");

        CHECK(res.plugins[1].name == "beta");
        REQUIRE(res.plugins[1].languages[0].extensions.size() == 1);
        CHECK(res.plugins[1].languages[0].extensions[0] == L".abc");

        REQUIRE(res.problems.size() == 1);
    }
}

TEST_CASE("loadPluginManifest: targets の読み込み") {
    TempDir tmp(L"targets");

    SUBCASE("正しい形 (exe や commands なし)") {
        const fs::path p = tmp.path / L"web" / L"plugin.json";
        writeText(p, R"({
            "name": "web",
            "title": "Web",
            "targets": {
                "when": ["package.json"],
                "command": ["{plugin}/bin/node-launch.exe", "{plugin}/targets.mjs"]
            }
        })");
        project::Problem prob;
        const auto m = app::loadPluginManifest(p, &prob);
        REQUIRE(m.has_value());
        REQUIRE(m->targets.has_value());
        REQUIRE(m->targets->when.size() == 1);
        CHECK(m->targets->when[0] == "package.json");
        REQUIRE(m->targets->command.size() == 2);
        CHECK(m->targets->command[0] == "{plugin}/bin/node-launch.exe");
        CHECK(m->targets->command[1] == "{plugin}/targets.mjs");
    }

    SUBCASE("when が空") {
        const fs::path p = tmp.path / L"empty_when" / L"plugin.json";
        writeText(p, R"({
            "name": "bad1",
            "title": "Bad1",
            "targets": {
                "when": [],
                "command": ["cmd"]
            }
        })");
        project::Problem prob;
        CHECK_FALSE(app::loadPluginManifest(p, &prob).has_value());
        CHECK_FALSE(prob.title.empty());
        CHECK_FALSE(prob.fix.empty());
    }

    SUBCASE("command が文字列でない") {
        const fs::path p = tmp.path / L"bad_cmd" / L"plugin.json";
        writeText(p, R"({
            "name": "bad2",
            "title": "Bad2",
            "targets": {
                "when": ["package.json"],
                "command": [123]
            }
        })");
        project::Problem prob;
        CHECK_FALSE(app::loadPluginManifest(p, &prob).has_value());
        CHECK_FALSE(prob.title.empty());
        CHECK_FALSE(prob.fix.empty());
    }
}

TEST_CASE("plugin.json の languageServers") {
    TempDir tmp(L"language_servers");

    SUBCASE("正しい形") {
        const fs::path p = tmp.path / L"ok" / L"plugin.json";
        writeText(p, R"({
            "name": "web",
            "title": "Web",
            "languageServers": [{
                "languages": ["typescript", "javascript"],
                "command": ["{plugin}/bin/node-launch.exe", "{plugin}/lsp.mjs", "--stdio"],
                "initializationOptions": { "preferences": { "quotePreference": "single" } }
            }]
        })");
        project::Problem prob;
        const auto m = app::loadPluginManifest(p, &prob);
        REQUIRE(m.has_value());
        REQUIRE(m->languageServers.size() == 1);
        const auto& lsp = m->languageServers[0];
        REQUIRE(lsp.languages.size() == 2);
        CHECK(lsp.languages[0] == "typescript");
        CHECK(lsp.languages[1] == "javascript");
        REQUIRE(lsp.command.size() == 3);
        CHECK(lsp.command[0] == "{plugin}/bin/node-launch.exe");
        CHECK(lsp.command[1] == "{plugin}/lsp.mjs");
        CHECK(lsp.command[2] == "--stdio");
        CHECK(lsp.initializationOptions["preferences"]["quotePreference"].str() == "single");
    }

    SUBCASE("languages が空") {
        const fs::path p = tmp.path / L"empty_langs" / L"plugin.json";
        writeText(p, R"({
            "name": "bad1",
            "title": "Bad1",
            "languageServers": [{
                "languages": [],
                "command": ["node", "lsp.js"]
            }]
        })");
        project::Problem prob;
        CHECK_FALSE(app::loadPluginManifest(p, &prob).has_value());
        CHECK_FALSE(prob.title.empty());
        CHECK_FALSE(prob.fix.empty());
    }

    SUBCASE("command が文字列でない") {
        const fs::path p = tmp.path / L"bad_cmd" / L"plugin.json";
        writeText(p, R"({
            "name": "bad2",
            "title": "Bad2",
            "languageServers": [{
                "languages": ["typescript"],
                "command": [123]
            }]
        })");
        project::Problem prob;
        CHECK_FALSE(app::loadPluginManifest(p, &prob).has_value());
        CHECK_FALSE(prob.title.empty());
        CHECK_FALSE(prob.fix.empty());
    }

    SUBCASE("同じ言語 ID の重なりと cpp/c の除外") {
        writeText(tmp.path / L"alpha" / L"plugin.json", R"({
            "name": "alpha",
            "title": "Alpha",
            "languageServers": [{
                "languages": ["typescript", "cpp"],
                "command": ["alpha-lsp"]
            }]
        })");
        writeText(tmp.path / L"beta" / L"plugin.json", R"({
            "name": "beta",
            "title": "Beta",
            "languageServers": [{
                "languages": ["typescript", "python", "c"],
                "command": ["beta-lsp"]
            }]
        })");
        const auto res = app::loadPlugins(tmp.path);
        REQUIRE(res.plugins.size() == 2);
        CHECK(res.plugins[0].name == "alpha");
        REQUIRE(res.plugins[0].languageServers.size() == 1);
        CHECK(res.plugins[0].languageServers[0].languages == std::vector<std::string>{"typescript"});
        CHECK(res.plugins[1].name == "beta");
        REQUIRE(res.plugins[1].languageServers.size() == 1);
        CHECK(res.plugins[1].languageServers[0].languages == std::vector<std::string>{"python"});
        CHECK(res.problems.size() == 3);
    }
}

// ---- previews ----

TEST_CASE("plugin.json の previews: 読み込みと、使う文書の判定") {
    TempDir tmp(L"previews");
    const fs::path dir = tmp.path / L"demo";
    writeText(dir / L"preview" / L"index.html", "<!DOCTYPE html>");
    writeText(dir / L"plugin.json", R"({
        "name": "demo", "title": "Demo",
        "previews": [
            { "id": "a", "title": "図を表示", "titleEn": "Show diagram", "languages": ["demo"], "extensions": [".DMO"], "page": "preview/index.html" },
            { "id": "b", "title": "B", "extensions": [".txt"], "contains": ["@startuml", "@startmindmap"], "page": "preview/index.html" }
        ]
    })");
    project::Problem prob;
    const auto m = app::loadPluginManifest(dir / L"plugin.json", &prob);
    REQUIRE(m.has_value());  // previews だけのプラグインも読める
    CHECK(m->warnings.empty());
    REQUIRE(m->previews.size() == 2);
    CHECK(m->previews[0].titleEn == "Show diagram");
    CHECK(core::samePath(m->previews[0].page, dir / L"preview" / L"index.html"));

    const auto never = []() -> std::string { FAIL("contains が無ければ本文は読まない"); return {}; };
    CHECK(app::previewApplies(m->previews[0], L"x.dmo", "demo", never));
    CHECK(app::previewApplies(m->previews[0], L"X.Dmo", "demo", never));
    CHECK_FALSE(app::previewApplies(m->previews[0], L"x.dmo", "cpp", never));  // languages と extensions の両方が合うときだけ
    CHECK_FALSE(app::previewApplies(m->previews[0], L"x.txt", "demo", never));
    const auto text = [](std::string s) { return [s] { return s; }; };
    CHECK(app::previewApplies(m->previews[1], L"x.txt", "plaintext", text("a\n@startmindmap\n")));
    CHECK_FALSE(app::previewApplies(m->previews[1], L"x.txt", "plaintext", text("@start")));
    CHECK_FALSE(app::previewApplies(m->previews[1], L"x.md", "plaintext", text("@startuml")));
}

TEST_CASE("同梱の glsl と wgsl の previews: 使う拡張子") {
    const fs::path plugins = fs::path(TEST_DATA_DIR).parent_path().parent_path() / L"plugins";
    const auto none = [] { return std::string(); };
    for (const auto& [name, yes, no] : {std::tuple<const wchar_t*, std::vector<const wchar_t*>, std::vector<const wchar_t*>>{
                                            L"glsl", {L"a.frag", L"a.glsl", L"A.FRAG", L"a.frag.glsl"}, {L"a.vert", L"a.comp", L"a.txt"}},
                                        {L"wgsl", {L"a.wgsl", L"dir/A.WGSL"}, {L"a.frag", L"a.wgsl.txt", L"wgsl"}}}) {
        // exe を持たない定義なので、そのまま読める。ページは配布前の置き場にもある
        project::Problem prob;
        const auto m = app::loadPluginManifest(plugins / name / L"plugin.json", &prob);
        REQUIRE(m.has_value());
        CHECK(m->warnings.empty());
        REQUIRE(m->previews.size() == 1);
        const std::string lang = core::toUtf8(name);
        for (const auto* f : yes) CHECK(app::previewApplies(m->previews[0], f, lang, none));
        for (const auto* f : no) CHECK_FALSE(app::previewApplies(m->previews[0], f, lang, none));
    }
}

TEST_CASE("plugin.json の previews: 不正な項目は理由を知らせて捨て、ほかは使う") {
    TempDir tmp(L"previews_bad");
    const fs::path dir = tmp.path / L"demo";
    writeText(dir / L"preview" / L"index.html", "<!DOCTYPE html>");
    writeText(dir / L"preview" / L"page.js", "");
    writeText(tmp.path / L"outside" / L"index.html", "<!DOCTYPE html>");
    // プラグインの外へ出るジャンクション (管理者でなくても作れる)
    const std::wstring link = L"cmd /c mklink /J \"" + (dir / L"linked").wstring() + L"\" \"" + (tmp.path / L"outside").wstring() + L"\" >nul";
    REQUIRE(_wsystem(link.c_str()) == 0);

    std::string abs = core::pathUtf8(dir / L"preview" / L"index.html");
    std::ranges::replace(abs, '\\', '/');  // JSON の中に入れる
    const auto entry = [](std::string id, std::string rest) {
        return "{\"id\":\"" + id + "\",\"title\":\"T\",\"extensions\":[\".a\"]," + rest + "}";
    };
    const std::vector<std::string> bad = {
        "1",
        entry("bad id", R"("page":"preview/index.html")"),
        R"({"id":"notitle","extensions":[".a"],"page":"preview/index.html"})",
        R"({"id":"nofilter","title":"T","page":"preview/index.html"})",
        R"({"id":"ext","title":"T","extensions":["a"],"page":"preview/index.html"})",
        R"({"id":"lang","title":"T","languages":["A B"],"page":"preview/index.html"})",
        entry("contains", R"("contains":[""],"page":"preview/index.html")"),
        entry("containsType", R"("contains":"x","page":"preview/index.html")"),
        entry("nopage", R"("x":1)"),
        entry("missing", R"("page":"preview/none.html")"),
        entry("js", R"("page":"preview/page.js")"),
        entry("up", R"("page":"../outside/index.html")"),
        entry("upInside", R"("page":"preview/../preview/index.html")"),
        entry("absolute", "\"page\":\"" + abs + "\""),
        entry("rooted", R"("page":"/preview/index.html")"),
        entry("unc", R"("page":"\\\\server.invalid\\share\\index.html")"),
        entry("stream", R"("page":"preview/index.html:x.html")"),
        entry("link", R"("page":"linked/index.html")"),
    };
    std::string list;
    for (const auto& b : bad) list += b + ",";
    list += entry("good", R"("page":"preview/index.html")") + "," + entry("good", R"("page":"preview/index.html")");  // 2 つめは id の重複
    writeText(dir / L"plugin.json", "{\"name\":\"demo\",\"title\":\"Demo\",\"previews\":[" + list + "]}");

    const auto loaded = app::loadPlugins(tmp.path);
    for (const auto& p : loaded.problems) INFO(p.title, " / ", p.detail);
    if (loaded.plugins.empty() && !loaded.problems.empty()) FAIL(loaded.problems[0].title, " / ", loaded.problems[0].detail);
    REQUIRE(loaded.plugins.size() == 1);
    REQUIRE(loaded.plugins[0].previews.size() == 1);
    CHECK(loaded.plugins[0].previews[0].id == "good");
    CHECK(loaded.problems.size() == bad.size() + 1);

    // 配列でない / 使える宣言が 1 つも残らない
    writeText(dir / L"plugin.json", R"({"name":"demo","title":"Demo","previews":{},"languages":[{"id":"demo","extensions":[".a"],"lexer":"cpp"}]})");
    auto again = app::loadPlugins(tmp.path);
    REQUIRE(again.plugins.size() == 1);
    CHECK(again.plugins[0].previews.empty());
    CHECK(again.problems.size() == 1);
    writeText(dir / L"plugin.json", R"({"name":"demo","title":"Demo","previews":[1]})");
    again = app::loadPlugins(tmp.path);
    CHECK(again.plugins.empty());
    CHECK(again.problems.size() == 1);
    std::error_code ec;
    fs::remove(dir / L"linked", ec);  // 先に外す (中身はたどらない)
}
