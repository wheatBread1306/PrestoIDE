// 新しいプロジェクトのプリセット展開・検証・書き出し、自前テンプレートの読み込み・展開・保存、WebAssembly プリセットの Emscripten 認識
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include <filesystem>
#include <string>

#include "app/project_template.cpp"
#include "core/files.h"
#include "project/internal.h"

namespace fs = std::filesystem;

namespace {

struct TempDir {
    fs::path path;
    explicit TempDir(const wchar_t* name) {
        path = fs::temp_directory_path() / (std::wstring(L"prestoide-newproj-test-") + name + L"-" + std::to_wstring(GetCurrentProcessId()));
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path, ec);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void writeFile(const fs::path& p, std::string_view bytes) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    REQUIRE(core::writeFileAtomic(p, bytes));
}

bool runGit(const fs::path& cwd, std::vector<std::wstring> args) {
    const core::Environment env = core::currentEnvironment();
    const fs::path gitExe = core::findOnPath(env, L"git.exe");
    if (gitExe.empty()) return false;
    core::Environment clean = env;
    for (const wchar_t* var : {L"GIT_DIR", L"GIT_WORK_TREE", L"GIT_INDEX_FILE", L"GIT_PREFIX"}) clean.erase(var);
    clean[L"GIT_TERMINAL_PROMPT"] = L"0";
    core::ProcessOptions opts;
    opts.exe = gitExe;
    opts.cwd = cwd;
    opts.env = &clean;
    opts.args = std::move(args);
    const core::RunResult r = core::run(opts, 30000);
    return r.started && !r.timedOut && r.exitCode == 0;
}

}  // namespace

TEST_CASE("validateProjectName") {
    CHECK_FALSE(app::validateProjectName("hello").has_value());
    CHECK_FALSE(app::validateProjectName("My_App-2").has_value());
    CHECK_FALSE(app::validateProjectName("a").has_value());

    CHECK(app::validateProjectName("").has_value());
    CHECK(app::validateProjectName("1app").has_value());
    CHECK(app::validateProjectName("_app").has_value());
    CHECK(app::validateProjectName("-app").has_value());
    CHECK(app::validateProjectName("my app").has_value());
    CHECK(app::validateProjectName("app.name").has_value());
    CHECK(app::validateProjectName("日本語").has_value());
}

TEST_CASE("validateTemplateName") {
    CHECK_FALSE(app::validateTemplateName("juce-plugin").has_value());
    CHECK_FALSE(app::validateTemplateName("自作テンプレート 1").has_value());

    CHECK(app::validateTemplateName("").has_value());
    CHECK(app::validateTemplateName("   ").has_value());
    CHECK(app::validateTemplateName(".").has_value());
    CHECK(app::validateTemplateName("..").has_value());
    CHECK(app::validateTemplateName(".hidden").has_value());
    CHECK(app::validateTemplateName("bad/name").has_value());
    CHECK(app::validateTemplateName("bad:name").has_value());
    CHECK(app::validateTemplateName("bad*name").has_value());
    CHECK(app::validateTemplateName("trailing.").has_value());
    CHECK(app::validateTemplateName("CON").has_value());
    CHECK(app::validateTemplateName("nul.txt").has_value());
}

TEST_CASE("expandTemplate uses double braces and leaves single braces untouched") {
    CHECK(app::expandTemplate("project({{name}} LANGUAGES CXX)", "demo") == "project(demo LANGUAGES CXX)");
    CHECK(app::expandTemplate("{{name}}/{{name}}.cpp", "my_app") == "my_app/my_app.cpp");
    CHECK(app::expandTemplate("std::format(\"{name}\", x)", "demo") == "std::format(\"{name}\", x)");
    CHECK(app::expandTemplate("no placeholder", "demo") == "no placeholder");
    CHECK(app::expandTemplate("", "demo") == "");
}

TEST_CASE("templatizeWord replaces only whole-word matches") {
    bool replaced = false;
    CHECK(app::templatizeWord("project(myapp LANGUAGES CXX)", "myapp", &replaced) == "project({{name}} LANGUAGES CXX)");
    CHECK(replaced);

    // myapp_core や xmyapp のような部分一致は変えない
    CHECK(app::templatizeWord("myapp_core xmyapp myapp2 _myapp", "myapp", &replaced) == "myapp_core xmyapp myapp2 _myapp");
    CHECK_FALSE(replaced);

    // 単語境界 (記号・パス区切り・拡張子) は置き換える
    CHECK(app::templatizeWord("include/myapp/myapp.h and myapp-cli", "myapp", &replaced) == "include/{{name}}/{{name}}.h and {{name}}-cli");
    CHECK(replaced);

    // 既に {{name}} がある場合は二重にしない
    CHECK(app::templatizeWord("{{name}} name", "name", &replaced) == "{{name}} {{name}}");
    CHECK(replaced);
}

TEST_CASE("renderPreset expands both paths and content") {
    const app::ProjectPreset custom{
        "custom",
        "Custom",
        "Desc",
        {
            {"src/{{name}}.cpp", "// {{name}}\nint main() { return 0; }\n"},
            {"include/{{name}}/{{name}}.h", "#pragma once\n// {{name}}\n"},
        },
    };
    const auto rendered = app::renderPreset(custom, "alpha_1");
    REQUIRE(rendered.size() == 2);
    CHECK(rendered[0].path == "src/alpha_1.cpp");
    CHECK(rendered[0].content.find("// alpha_1\n") != std::string::npos);
    CHECK(rendered[1].path == "include/alpha_1/alpha_1.h");
    CHECK(rendered[1].content.find("// alpha_1\n") != std::string::npos);
}

TEST_CASE("builtinPresets and writeProjectFiles") {
    const auto& presets = app::builtinPresets();
    REQUIRE(presets.size() == 3);
    CHECK(presets[0].id == "console");
    CHECK(presets[1].id == "win32");
    CHECK(presets[2].id == "wasm");

    for (const auto& preset : presets) {
        TempDir dir(core::toWide(preset.id).c_str());
        const auto rendered = app::renderPreset(preset, "SampleApp");
        std::string err;
        REQUIRE(app::writeProjectFiles(dir.path, rendered, &err));
        CHECK(err.empty());

        CHECK(fs::exists(dir.path / "CMakeLists.txt"));
        CHECK(fs::exists(dir.path / "src/main.cpp"));
        CHECK(fs::exists(dir.path / ".gitignore"));
        CHECK_FALSE(fs::exists(dir.path / "README.md"));

        const auto cmake = core::readFile(dir.path / "CMakeLists.txt");
        REQUIRE(cmake.has_value());
        CHECK(cmake->find("project(SampleApp") != std::string::npos);
        CHECK(cmake->find("CMAKE_CXX_STANDARD 20") != std::string::npos);
        CHECK(cmake->find("{{name}}") == std::string::npos);

        const auto mainCpp = core::readFile(dir.path / "src/main.cpp");
        REQUIRE(mainCpp.has_value());
        CHECK(mainCpp->find("SampleApp") != std::string::npos);
        CHECK(mainCpp->find("{{name}}") == std::string::npos);

        const auto gitignore = core::readFile(dir.path / ".gitignore");
        REQUIRE(gitignore.has_value());
        CHECK(gitignore->find("cmake-build-*/") != std::string::npos);
        CHECK(gitignore->find("build/") != std::string::npos);
        CHECK(gitignore->find(".cache/") != std::string::npos);
    }
}

TEST_CASE("wasm preset is recognized as Emscripten by project::detail::Presets") {
    const auto& presets = app::builtinPresets();
    const auto& wasm = presets[2];
    REQUIRE(wasm.id == "wasm");

    TempDir dir(L"wasm-detect");
    std::string err;
    REQUIRE(app::writeProjectFiles(dir.path, app::renderPreset(wasm, "WasmDemo"), &err));
    CHECK(fs::exists(dir.path / "CMakePresets.json"));

    const auto loaded = project::detail::Presets::load(dir.path);
    CHECK(loaded.present());
    const core::Environment emptyEnv;
    CHECK(loaded.needsEmscripten(emptyEnv));

    const auto dbg = loaded.describe("wasm-debug", emptyEnv);
    CHECK(dbg.config.toolchain == project::Toolchain::Emscripten);
    CHECK_FALSE(dbg.config.release);
    CHECK(dbg.config.buildDir == (dir.path / L"cmake-build-wasm-debug"));

    const auto rel = loaded.describe("wasm-release", emptyEnv);
    CHECK(rel.config.toolchain == project::Toolchain::Emscripten);
    CHECK(rel.config.release);
    CHECK(rel.config.buildDir == (dir.path / L"cmake-build-wasm-release"));
}

TEST_CASE("writeProjectFiles rejects path traversal") {
    TempDir dir(L"traversal");
    std::string err;
    CHECK_FALSE(app::writeProjectFiles(dir.path, {{"../escape.txt", "x"}}, &err));
    CHECK_FALSE(err.empty());
}

TEST_CASE("readTemplateDescription and listUserTemplates") {
    TempDir root(L"tmpl-desc");

    // README.md に見出しと説明がある
    writeFile(root.path / "juce_synth" / "README.md",
              "# JUCE Synth\n\n## Overview\n\nシンセサイザーのひな形です。\n次の行\n");

    // Setext 見出しの後に説明がある
    writeFile(root.path / "setext_tmpl" / "README.md",
              "Title\n=====\n\nSetext の後の説明\n");

    // README.md がない
    writeFile(root.path / "no_readme" / "CMakeLists.txt", "project({{name}})\n");

    // 見出しだけの README.md
    writeFile(root.path / "only_heading" / "README.md", "# Only Heading\n## Sub\n");

    // ドット始まりの作業フォルダーは無視する
    writeFile(root.path / ".staging-123" / "a.txt", "x");

    CHECK(app::readTemplateDescription(root.path / "juce_synth") == "シンセサイザーのひな形です。");
    CHECK(app::readTemplateDescription(root.path / "setext_tmpl") == "Setext の後の説明");
    CHECK(app::readTemplateDescription(root.path / "no_readme") == "自分のテンプレート");
    CHECK(app::readTemplateDescription(root.path / "only_heading") == "自分のテンプレート");

    const auto list = app::listUserTemplates(root.path);
    REQUIRE(list.size() == 4);
    CHECK(list[0].name == "juce_synth");
    CHECK(list[0].description == "シンセサイザーのひな形です。");
    CHECK(list[1].name == "no_readme");
    CHECK(list[1].description == "自分のテンプレート");
    CHECK(list[2].name == "only_heading");
    CHECK(list[2].description == "自分のテンプレート");
    CHECK(list[3].name == "setext_tmpl");
    CHECK(list[3].description == "Setext の後の説明");
}

TEST_CASE("instantiateUserTemplate expands text, filenames, folder names, preserves binary, skips .git") {
    TempDir tmpl(L"inst-src");
    TempDir dest(L"inst-dst");

    writeFile(tmpl.path / "CMakeLists.txt", "project({{name}} LANGUAGES CXX)\n// keep {name}\n");
    writeFile(tmpl.path / "src" / "{{name}}" / "{{name}}.cpp", "// {{name}}\n");
    const std::string binData = std::string("BIN\0{{name}}\x01\x02", 14);
    writeFile(tmpl.path / "assets" / "{{name}}.bin", binData);
    writeFile(tmpl.path / ".git" / "HEAD", "ref: refs/heads/main\n");

    std::string err;
    REQUIRE(app::instantiateUserTemplate(tmpl.path, dest.path, "synth_app", &err));
    CHECK(err.empty());

    const auto cmake = core::readFile(dest.path / "CMakeLists.txt");
    REQUIRE(cmake.has_value());
    CHECK(*cmake == "project(synth_app LANGUAGES CXX)\n// keep {name}\n");

    const auto cpp = core::readFile(dest.path / "src" / "synth_app" / "synth_app.cpp");
    REQUIRE(cpp.has_value());
    CHECK(*cpp == "// synth_app\n");

    const auto bin = core::readFile(dest.path / "assets" / "synth_app.bin");
    REQUIRE(bin.has_value());
    CHECK(*bin == binData);

    CHECK_FALSE(fs::exists(dest.path / ".git"));
}

TEST_CASE("planSaveTemplate and executeSaveTemplate exclude build artifacts and replace whole words only") {
    TempDir src(L"save-src");
    TempDir tmplRoot(L"save-dst");

    writeFile(src.path / "CMakeLists.txt",
              "project(myapp LANGUAGES CXX)\n# myapp_core and xmyapp stay\nadd_executable(myapp src/myapp/myapp.cpp)\n");
    writeFile(src.path / "src" / "myapp" / "myapp.cpp", "// myapp\nint myapp_core = 0;\n");
    const std::string binData = std::string("PNG\0myapp\xff", 10);
    writeFile(src.path / "data" / "myapp.dat", binData);

    // 除外されるべきフォルダー
    writeFile(src.path / ".git" / "HEAD", "ref: refs/heads/main\n");
    writeFile(src.path / "cmake-build-presto-dev" / "CMakeCache.txt", "cache\n");
    writeFile(src.path / "cmake-build-debug" / "a.obj", "obj\n");
    writeFile(src.path / "build" / "out.exe", "exe\n");
    writeFile(src.path / ".cache" / "idx", "idx\n");
    writeFile(src.path / ".vs" / "settings.json", "{}\n");
    writeFile(src.path / ".idea" / "misc.xml", "<xml/>\n");

    const core::Environment emptyEnv;
    const auto plan = app::planSaveTemplate(src.path, "myapp", emptyEnv);
    REQUIRE(plan.ok);
    CHECK(plan.files.size() == 3);
    CHECK(plan.replaceFileCount == 3);  // CMakeLists.txt (本文), src/myapp/myapp.cpp (パス+本文), data/myapp.dat (パス)

    const fs::path destDir = tmplRoot.path / "my_saved";
    std::string err;
    REQUIRE(app::executeSaveTemplate(plan, destDir, &err));
    CHECK(err.empty());

    CHECK_FALSE(fs::exists(destDir / ".git"));
    CHECK_FALSE(fs::exists(destDir / "cmake-build-presto-dev"));
    CHECK_FALSE(fs::exists(destDir / "cmake-build-debug"));
    CHECK_FALSE(fs::exists(destDir / "build"));
    CHECK_FALSE(fs::exists(destDir / ".cache"));
    CHECK_FALSE(fs::exists(destDir / ".vs"));
    CHECK_FALSE(fs::exists(destDir / ".idea"));

    const auto cmake = core::readFile(destDir / "CMakeLists.txt");
    REQUIRE(cmake.has_value());
    CHECK(*cmake == "project({{name}} LANGUAGES CXX)\n# myapp_core and xmyapp stay\nadd_executable({{name}} src/{{name}}/{{name}}.cpp)\n");

    const auto cpp = core::readFile(destDir / "src" / "{{name}}" / "{{name}}.cpp");
    REQUIRE(cpp.has_value());
    CHECK(*cpp == "// {{name}}\nint myapp_core = 0;\n");

    // バイナリはファイル名だけ置き換わり、本文はそのまま
    const auto bin = core::readFile(destDir / "data" / "{{name}}.dat");
    REQUIRE(bin.has_value());
    CHECK(*bin == binData);
}

TEST_CASE("planSaveTemplate in a git repository respects .gitignore and excludes cmake-build-*") {
    const core::Environment env = core::currentEnvironment();
    if (core::findOnPath(env, L"git.exe").empty()) return;

    TempDir repo(L"save-git");
    REQUIRE(runGit(repo.path, {L"init"}));

    writeFile(repo.path / ".gitignore", "ignored_dir/\n*.log\n");
    writeFile(repo.path / "CMakeLists.txt", "project(gitapp LANGUAGES CXX)\n");
    writeFile(repo.path / "src" / "main.cpp", "// untracked but not ignored\n");
    writeFile(repo.path / "ignored_dir" / "secret.txt", "skip\n");
    writeFile(repo.path / "debug.log", "skip\n");
    // .gitignore に書いていなくても cmake-build-* は必ず除く
    writeFile(repo.path / "cmake-build-custom" / "cache.txt", "skip\n");
    REQUIRE(runGit(repo.path, {L"add", L".gitignore", L"CMakeLists.txt"}));

    const auto plan = app::planSaveTemplate(repo.path, "gitapp", env);
    REQUIRE(plan.ok);

    TempDir tmplRoot(L"save-git-dst");
    std::string err;
    REQUIRE(app::executeSaveTemplate(plan, tmplRoot.path / "git_tmpl", &err));

    CHECK(fs::exists(tmplRoot.path / "git_tmpl" / ".gitignore"));
    CHECK(fs::exists(tmplRoot.path / "git_tmpl" / "CMakeLists.txt"));
    CHECK(fs::exists(tmplRoot.path / "git_tmpl" / "src" / "main.cpp"));
    CHECK_FALSE(fs::exists(tmplRoot.path / "git_tmpl" / "ignored_dir"));
    CHECK_FALSE(fs::exists(tmplRoot.path / "git_tmpl" / "debug.log"));
    CHECK_FALSE(fs::exists(tmplRoot.path / "git_tmpl" / "cmake-build-custom"));
    CHECK_FALSE(fs::exists(tmplRoot.path / "git_tmpl" / ".git"));
}
