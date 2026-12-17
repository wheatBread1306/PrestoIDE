// probe.exe (engine 側のサブコマンド) の正解。隣に probe.exe が無ければ飛ばす
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include <algorithm>
#include <fstream>
#include <string>

#include "core/files.h"
#include "core/process.h"
#include "core/text.h"

namespace fs = std::filesystem;

namespace {

void write(const fs::path& p, std::string_view s) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << s;
}
bool has(const std::string& s, std::string_view p) { return s.find(p) != std::string::npos; }

struct Fixture {
    fs::path dir = fs::temp_directory_path() / (L"cpp-editor-probe-" + std::to_wstring(GetCurrentProcessId()));
    fs::path exe = core::exeDir() / L"probe.exe";
    bool ready = fs::exists(exe);
    Fixture() {
        if (!ready) MESSAGE("probe.exe が無いので飛ばします");
        fs::create_directories(dir);
        SetEnvironmentVariableW(L"CPP_EDITOR_DATA", (dir / L"data").c_str());
        write(dir / L"p/CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(p LANGUAGES CXX)\nadd_compile_options(/utf-8 /W4)\nadd_executable(app main.cpp)\n");
    }
    core::RunResult run(std::vector<std::wstring> args) {
        core::ProcessOptions o;
        o.exe = exe;
        o.args = std::move(args);
        return core::run(o, 180000);
    }
};

}  // namespace

TEST_CASE("errors / build / run / asm / 要約") {
    Fixture f;
    if (!f.ready) return;
    const fs::path root = f.dir / L"p";
    write(root / L"main.cpp", "#include <cstdio>\nvoid unusedArg(int argc) {}\nint main() {\n    return nope;\n}\n");

    // cl はエラーのある関数の C4100 を出さないので、警告は別の関数で出す
    auto r = f.run({L"errors", root.wstring()});
    CHECK(r.exitCode == 1);
    CHECK(has(r.out, "main.cpp:4: error C2065: 'nope'"));  // root からの相対パス
    CHECK(has(r.out, "main.cpp:2: warning C4100:"));
    CHECK(!has(r.out, "Building CXX"));
    CHECK(std::count(r.out.begin(), r.out.end(), '\n') <= 4);

    write(root / L"main.cpp", "#include <cstdio>\nint main() {\n    std::puts(\"日本語の出力\");\n    return 3;\n}\n");
    r = f.run({L"errors", root.wstring()});
    CHECK(r.exitCode == 0);
    CHECK(r.out == "エラー 0、警告 0\n");

    r = f.run({L"build", root.wstring(), L"app"});
    CHECK(r.exitCode == 0);
    r = f.run({L"run", root.wstring(), L"app"});
    CHECK(r.exitCode == 3);  // 動かしたプログラムの終了コードをそのまま返す
    CHECK(has(r.out, "日本語の出力"));
    r = f.run({L"run", root.wstring(), L"nothing"});
    CHECK(r.exitCode == 2);

    r = f.run({L"asm", root.wstring(), (root / L"main.cpp").wstring()});
    CHECK(r.exitCode == 0);
    CHECK(has(r.out, "main"));
    CHECK(has(r.out, "    4 | "));  // 対応するソースの行

    r = f.run({root.wstring()});
    CHECK(r.exitCode == 0);
    CHECK(has(r.out, "app"));
}

TEST_CASE("使い方の間違い") {
    Fixture f;
    if (!f.ready) return;
    CHECK(f.run({}).exitCode == 2);
    CHECK(f.run({L"errors"}).exitCode == 2);
    CHECK(f.run({L"errors", L"S:\\どこにもない"}).exitCode == 2);
    const auto r = f.run({L"errors", (f.dir / L"data").wstring()});  // CMakeLists.txt が無い
    CHECK(r.exitCode == 2);
    CHECK(has(r.out + r.err, "CMakeLists.txt がありません"));
}
