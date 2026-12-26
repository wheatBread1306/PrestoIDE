// 同梱プラグイン java の単体テスト。定義 (plugins/java/plugin.json)、JDK の版の読み取り、対象の一覧
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "app/plugin_manifest.cpp"
#include "app/plugin_targets.cpp"
#include "app/project_template.cpp"
#include "editor/file_text.cpp"

#include "../plugins/java/java_find.h"
#include "../plugins/java/java_targets.h"

using namespace app;
namespace fs = std::filesystem;

namespace {

fs::path manifestPath() { return fs::path(__FILE__).parent_path().parent_path() / L"plugins" / L"java" / L"plugin.json"; }

struct TempDir {
    fs::path path = fs::temp_directory_path() / (L"presto_java_test_" + std::to_wstring(GetCurrentProcessId()));
    TempDir() { clear(), fs::create_directories(path); }
    ~TempDir() { clear(); }
    void clear() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    void write(const fs::path& rel, const std::string& text = "") const {
        fs::create_directories((path / rel).parent_path());
        std::ofstream(path / rel, std::ios::binary) << text;
    }
    std::vector<PluginTarget> targets() const {
        Expand e;
        e.plugin = L"C:/p";
        e.folder = path;
        std::vector<std::string> errors;
        auto r = parseTargets(json::parse(java_targets::list(path)), "java", e, &errors);
        CHECK(errors.empty());
        return r;
    }
    std::vector<std::string> names() const {
        std::vector<std::string> out;
        for (const auto& t : targets()) out.push_back(t.name);
        return out;
    }
};

}  // namespace

TEST_CASE("同梱プラグイン java の定義") {
    project::Problem prob;
    const auto m = loadPluginManifest(manifestPath(), &prob);
    REQUIRE_MESSAGE(m.has_value(), prob.title);
    REQUIRE(m->languages.size() == 1);
    CHECK(m->languages[0].id == "java");
    REQUIRE(m->languageServers.size() == 1);
    CHECK(m->languageServers[0].command == std::vector<std::string>{"{plugin}/bin/java-bridge.exe", "ls", "{folder}"});
    REQUIRE(m->debuggers.size() == 1);
    CHECK(m->debuggers[0].tcp);
    CHECK(m->debuggers[0].launch["file"].str() == "{file}");
    CHECK(m->targets.has_value());
}

TEST_CASE("JDK の版") {
    CHECK(java::parseRelease("IMPLEMENTOR=\"x\"\nJAVA_VERSION=\"21.0.12\"\n") == 21);
    CHECK(java::parseRelease("JAVA_VERSION=\"25\"") == 25);
    CHECK(java::parseRelease("JAVA_VERSION=\"1.8.0_402\"") == 8);
    CHECK(java::parseRelease("") == 0);
}

TEST_CASE("存在しない JAVA_HOME は飛ばし、版の条件に合うものを選ぶ") {
    TempDir t;
    t.write(L"jdk17/bin/java.exe");
    t.write(L"jdk17/release", "JAVA_VERSION=\"17.0.1\"");
    t.write(L"pf/Java/jdk-21/bin/java.exe");
    t.write(L"pf/Java/jdk-21/release", "JAVA_VERSION=\"21.0.1\"");
    t.write(L"pf/Java/jdk-25/bin/java.exe");
    t.write(L"pf/Java/jdk-25/release", "JAVA_VERSION=\"25.0.1\"");
    for (const wchar_t* v : {L"PATH", L"LOCALAPPDATA", L"USERPROFILE"}) SetEnvironmentVariableW(v, t.path.c_str());
    SetEnvironmentVariableW(L"ProgramFiles", (t.path / L"pf").c_str());
    SetEnvironmentVariableW(L"JAVA_HOME", (t.path / L"none").c_str());
    CHECK(java::find().version == 25);
    SetEnvironmentVariableW(L"JAVA_HOME", (t.path / L"jdk17").c_str());
    CHECK(java::find().version == 17);
    CHECK(java::find(21).version == 25);
    CHECK(java::find(26).home.empty());
}

TEST_CASE("対象: Gradle、Maven、Main.java") {
    TempDir t;
    CHECK(t.targets().empty());
    t.write(L"src/Main.java");
    CHECK(t.names() == std::vector<std::string>{"java src/Main.java"});
    t.write(L"pom.xml");
    CHECK(t.names() == std::vector<std::string>{"mvn compile", "mvn test", "mvn package"});
    CHECK(t.targets()[0].command[2] == L"mvn");
    t.write(L"settings.gradle.kts");
    CHECK(t.names() == std::vector<std::string>{"gradle build", "gradle test"});
    t.write(L"app/build.gradle.kts", "plugins {\n    application\n}\n");
    t.write(L"gradlew.bat");
    CHECK(t.names() == std::vector<std::string>{"gradle build", "gradle run", "gradle test"});
    const auto run = t.targets()[1];
    CHECK(core::samePath(run.command[2], t.path / L"gradlew.bat"));
    CHECK(core::samePath(run.command[4], L"C:/p/presto.gradle"));
    CHECK(run.debug["type"].str() == "java");
}

TEST_CASE("コンパイラの出力から場所を読む") {
    TempDir t;
    t.write(L"pom.xml");
    const auto problems = t.targets()[0].problems;
    for (const char* line : {"C:\\p\\Main.java:5: error: ';' expected", "C:\\p\\Main.java:5: エラー: ';'がありません", "[ERROR] /C:/p/Main.java:[5,20] ';' expected"}) {
        const auto d = matchProblem(line, problems, t.path);
        REQUIRE_MESSAGE(d, line);
        CHECK(core::samePath(d->file, L"C:/p/Main.java"));
        CHECK(d->line == 5);
        CHECK(d->severity == project::Severity::Error);
    }
    const auto w = matchProblem("[WARNING] /C:/p/Main.java:[7,1] deprecated", problems, t.path);
    REQUIRE(w);
    CHECK(w->severity == project::Severity::Warning);
    CHECK_FALSE(matchProblem("[ERROR] COMPILATION ERROR : ", problems, t.path));
}
