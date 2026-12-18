// 同梱プラグイン csharp の定義 (plugins/csharp/plugin.json) の単体テスト。読み込みと、言語サーバー・デバッガー・対象の宣言
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "app/plugin_manifest.cpp"
#include "app/project_template.cpp"
#include "editor/file_text.cpp"

using namespace app;
namespace fs = std::filesystem;

namespace {

fs::path manifestPath() { return fs::path(__FILE__).parent_path().parent_path() / L"plugins" / L"csharp" / L"plugin.json"; }

}  // namespace

TEST_CASE("同梱プラグイン csharp の定義") {
    REQUIRE(fs::exists(manifestPath()));
    project::Problem prob;
    const auto m = loadPluginManifest(manifestPath(), &prob);
    REQUIRE_MESSAGE(m.has_value(), prob.title);
    CHECK(m->name == "csharp");

    // 言語サーバー: .NET の起動役を通して csharp-ls を動かす
    REQUIRE(m->languageServers.size() == 1);
    CHECK(m->languageServers[0].languages == std::vector<std::string>{"csharp"});
    REQUIRE(m->languageServers[0].command.size() == 2);
    CHECK(m->languageServers[0].command[0] == "{plugin}/bin/csharp-launch.exe");
    CHECK(m->languageServers[0].command[1] == "{plugin}/bin/csharp-ls/CSharpLanguageServer.dll");

    // デバッガー: netcoredbg も起動役を通す (コンソールのコードページを UTF-8 にするため)
    REQUIRE(m->debuggers.size() == 1);
    CHECK(m->debuggers[0].type == "coreclr");
    CHECK_FALSE(m->debuggers[0].tcp);
    REQUIRE(m->debuggers[0].command.size() >= 3);
    CHECK(m->debuggers[0].command[0] == "{plugin}/bin/csharp-launch.exe");
    CHECK(m->debuggers[0].command[1] == "--run");

    // 実行の対象: プロジェクトの名前は決まっていないので、ワイルドカードで探す
    REQUIRE(m->targets.has_value());
    CHECK(m->targets->when == std::vector<std::string>{"*.sln", "*.slnx", "*.csproj"});
    REQUIRE_FALSE(m->targets->command.empty());
    CHECK(m->targets->command[0] == "{plugin}/bin/csharp-targets.exe");
}
