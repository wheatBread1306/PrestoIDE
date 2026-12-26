// 同梱プラグイン kotlin の単体テスト。定義 (plugins/kotlin/plugin.json) と、java プラグインの Gradle の対象が Kotlin のエラーを読むこと
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "app/plugin_manifest.cpp"
#include "app/plugin_targets.cpp"
#include "app/project_template.cpp"
#include "editor/file_text.cpp"

#include "../plugins/java/java_targets.h"

using namespace app;
namespace fs = std::filesystem;

TEST_CASE("同梱プラグイン kotlin の定義") {
    project::Problem prob;
    const auto m = loadPluginManifest(fs::path(__FILE__).parent_path().parent_path() / L"plugins" / L"kotlin" / L"plugin.json", &prob);
    REQUIRE_MESSAGE(m.has_value(), prob.title);
    REQUIRE(m->languages.size() == 1);
    CHECK(m->languages[0].id == "kotlin");
    CHECK(m->languageServers.empty());
}

TEST_CASE("Gradle の Kotlin のエラー") {
    const fs::path dir = fs::temp_directory_path() / (L"presto_kotlin_test_" + std::to_wstring(GetCurrentProcessId()));
    fs::create_directories(dir);
    std::ofstream(dir / L"build.gradle.kts") << "plugins {\n    kotlin(\"jvm\")\n    application\n}\n";
    Expand e;
    e.plugin = L"C:/p";
    e.folder = dir;
    std::vector<std::string> errors;
    const auto targets = parseTargets(json::parse(java_targets::list(dir)), "java", e, &errors);
    std::error_code ec;
    fs::remove_all(dir, ec);
    CHECK(errors.empty());
    REQUIRE(targets.size() == 3);
    CHECK(targets[1].name == "gradle run");

    const auto err = matchProblem("e: file:///C:/p/src/Main.kt:6:50 Initializer type mismatch: expected 'Int', actual 'String'.", targets[0].problems, {});
    REQUIRE(err);
    CHECK(core::samePath(err->file, L"C:/p/src/Main.kt"));
    CHECK(err->line == 6);
    CHECK(err->col == 50);
    CHECK(err->severity == project::Severity::Error);
    CHECK(err->message == "Initializer type mismatch: expected 'Int', actual 'String'.");

    CHECK_FALSE(matchProblem("w: file:///C:/p/build.gradle.kts:2:1 'x' is deprecated.", targets[0].problems, {}));  // エラーとして出さない
}
