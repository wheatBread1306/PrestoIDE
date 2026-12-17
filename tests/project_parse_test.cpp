// parseDiagnostics / findCompileCommand の正解。data/engine/*.txt は実際の出力の生バイト
// (msvc-*.txt は CP932 の行と UTF-8 の行が混ざっている。cl は CP932、ninja は UTF-8)
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "project/internal.h"
#include "project/project.h"

namespace fs = std::filesystem;
using project::Diagnostic;
using project::Severity;

namespace {

const fs::path kSrc = L"S:\\Documents\\Projects\\cpp-editor\\build-mid-e\\diag";
const fs::path kBuild = L"S:\\work\\build";

std::vector<Diagnostic> parse(const char* name, const fs::path& base = kBuild) {
    std::ifstream in(fs::path(TEST_DATA_DIR) / "engine" / name, std::ios::binary);
    REQUIRE(in.good());
    const std::string s{std::istreambuf_iterator<char>(in), {}};
    return project::parseDiagnostics(s, base);
}
std::vector<Diagnostic> only(const std::vector<Diagnostic>& ds, Severity s) {
    std::vector<Diagnostic> r;
    std::copy_if(ds.begin(), ds.end(), std::back_inserter(r), [&](const Diagnostic& d) { return d.severity == s; });
    return r;
}
const Diagnostic* code(const std::vector<Diagnostic>& ds, std::string_view c) {
    auto it = std::find_if(ds.begin(), ds.end(), [&](const Diagnostic& d) { return d.code == c; });
    return it == ds.end() ? nullptr : &*it;
}
bool has(const std::string& s, std::string_view p) { return s.find(p) != std::string::npos; }

void write(const fs::path& p, std::string_view s) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << s;
}
fs::path tempDir(const wchar_t* name) {
    const fs::path d = fs::temp_directory_path() / (std::wstring(L"cpp-editor-parse-") + std::to_wstring(GetCurrentProcessId())) / name;
    fs::remove_all(d);
    fs::create_directories(d);
    return d;
}

}  // namespace

TEST_CASE("MSVC 日本語版のビルド出力") {
    const auto ds = parse("msvc-build.txt");
    const auto errors = only(ds, Severity::Error);
    // C1083 x1, LNK2019 x2, LNK1120 x1, bad.cpp の C2065 C2440 C2143 C3861
    CHECK(errors.size() == 8);
    // h.h の C4244 と C4100 は 4 つの .cpp から出るが 1 件ずつ。warn.cpp の 3 件と合わせて 5
    CHECK(only(ds, Severity::Warning).size() == 5);

    const auto* e = code(ds, "C2065");
    REQUIRE(e);
    CHECK(e->file == kSrc / L"bad.cpp");
    CHECK(e->line == 5);
    CHECK(e->col == 0);
    CHECK(e->message == "'undeclaredName': 定義されていない識別子です。");

    const auto* inc = code(ds, "C1083");
    REQUIRE(inc);
    CHECK(inc->severity == Severity::Error);  // fatal error
    CHECK(inc->file == kSrc / L"日本 語" / L"noinc.cpp");
    CHECK(inc->line == 1);

    const auto* link = code(ds, "LNK2019");
    REQUIRE(link);
    CHECK(link->file.empty());
    CHECK(link->line == 0);
    CHECK(link->message.starts_with("nolink.cpp.obj: 未解決の外部シンボル"));
    CHECK(has(link->message, "missing(int)"));
}

TEST_CASE("実行中の exe に書けない / リソース / オプションの警告") {
    auto ds = parse("msvc-locked-exe.txt");
    REQUIRE(ds.size() == 1);  // 「メモ: インクルード ファイル:」は拾わない
    CHECK(ds[0].code == "LNK1168");
    CHECK(ds[0].severity == Severity::Error);
    CHECK(ds[0].file.empty());
    CHECK(ds[0].message.starts_with("l.exe を書き込み用に開けません"));

    ds = parse("rc-error.txt");
    REQUIRE(ds.size() == 1);
    CHECK(ds[0].code == "RC2135");
    CHECK(ds[0].file.filename() == L"a.rc");
    CHECK(ds[0].line == 1);
    CHECK(ds[0].message == "file not found: none.ico");

    ds = parse("cl-option-warning.txt");
    REQUIRE(ds.size() == 1);
    CHECK(ds[0].code == "D9002");
    CHECK(ds[0].severity == Severity::Warning);
}

TEST_CASE("emcc (clang) のビルド出力") {
    const auto ds = parse("emcc-build.txt");
    const auto errors = only(ds, Severity::Error);
    // なし.h, bad.cpp x4, wasm-ld x2。長い「em++: error: '...wasm-ld.exe' ... failed」は数えない
    CHECK(errors.size() == 7);
    // h.h の 2 件は重複を除く。warn.cpp の 4 件と合わせて 6
    CHECK(only(ds, Severity::Warning).size() == 6);

    const auto it = std::find_if(errors.begin(), errors.end(), [](const Diagnostic& d) { return has(d.message, "undeclaredName"); });
    REQUIRE(it != errors.end());
    CHECK(it->file == kSrc / L"bad.cpp");
    CHECK(it->line == 5);
    CHECK(it->col == 15);

    const auto* w = code(ds, "-Wliteral-conversion");
    REQUIRE(w);
    CHECK(w->file == kSrc / L"h.h");  // "diag\h.h" のように区切りが混ざって出てくる
    CHECK(w->line == 2);
    CHECK(w->col == 50);
    CHECK(w->message == "implicit conversion from 'double' to 'int' changes value from 3.5 to 3");

    const auto ld = std::find_if(errors.begin(), errors.end(), [](const Diagnostic& d) { return has(d.message, "undefined symbol: missingC"); });
    REQUIRE(ld != errors.end());
    CHECK(ld->file.empty());
}

TEST_CASE("CMake の構成の出力") {
    const fs::path root = L"S:\\proj";
    const auto ds = parse("cmake-errors.txt", root);
    const auto errors = only(ds, Severity::Error);
    REQUIRE(errors.size() == 2);
    CHECK(errors[0].file == root / L"sub.cmake");
    CHECK(errors[0].line == 3);
    CHECK(errors[0].code == "CMake");
    CHECK(has(errors[0].message, "関数の中"));
    CHECK(has(errors[0].message, "2 行目"));
    CHECK(!has(errors[0].message, "Call Stack"));
    CHECK(errors[1].line == 7);
    CHECK(has(errors[1].message, "which is not built by this project."));  // 折り返しはつなぐ
    CHECK(only(ds, Severity::Warning).size() == 4);

    const auto plain = project::parseDiagnostics("CMake Error: CMAKE_CXX_COMPILER not set, after EnableLanguage\r\n", root);
    REQUIRE(plain.size() == 1);
    CHECK(plain[0].file.empty());
    CHECK(plain[0].message == "CMAKE_CXX_COMPILER not set, after EnableLanguage");
}

TEST_CASE("書式の違い") {
    const auto rel = project::parseDiagnostics("..\\src\\a.cpp(12,34): error C2065: 'x'\n", L"S:\\p\\build");
    REQUIRE(rel.size() == 1);
    CHECK(rel[0].file == fs::path(L"S:\\p\\src\\a.cpp"));
    CHECK(rel[0].line == 12);
    CHECK(rel[0].col == 34);
    const auto ja = project::parseDiagnostics("S:\\a.cpp(3): エラー C2065: 'x'\nS:\\a.cpp(4): 警告 C4100: 'y'\n", kBuild);
    REQUIRE(ja.size() == 2);
    CHECK(ja[0].severity == Severity::Error);
    CHECK(ja[1].severity == Severity::Warning);
    CHECK(project::parseDiagnostics("", kBuild).empty());
    CHECK(project::parseDiagnostics("[1/2] Building CXX object error.cpp.obj\nno error here: ok\n  0 error(s)\n", kBuild).empty());
}

TEST_CASE("clang-cl のエラーと警告") {
    const std::string text =
        "..\\src\\a.cpp(12,34): error: use of undeclared identifier 'x'\n"
        "S:\\p\\src\\b.cpp(5,9): warning: unused variable 'y' [-Wunused-variable]\n"
        "S:\\p\\src\\c.cpp(1,10): fatal error: 'nope.h' file not found\n"
        "S:\\p\\src\\b.cpp(2,5): note: declared here\n"
        "S:\\p\\src\\d.cpp(7): error: expected ';'\n"
        "clang-cl: error: no input files\n";
    const auto ds = project::parseDiagnostics(text, L"S:\\p\\build");
    REQUIRE(ds.size() == 6);

    CHECK(ds[0].file == fs::path(L"S:\\p\\src\\a.cpp"));
    CHECK(ds[0].line == 12);
    CHECK(ds[0].col == 34);
    CHECK(ds[0].severity == Severity::Error);
    CHECK(ds[0].message == "use of undeclared identifier 'x'");

    CHECK(ds[1].file == fs::path(L"S:\\p\\src\\b.cpp"));
    CHECK(ds[1].line == 5);
    CHECK(ds[1].col == 9);
    CHECK(ds[1].severity == Severity::Warning);
    CHECK(ds[1].code == "-Wunused-variable");
    CHECK(ds[1].message == "unused variable 'y'");

    CHECK(ds[2].file == fs::path(L"S:\\p\\src\\c.cpp"));
    CHECK(ds[2].line == 1);
    CHECK(ds[2].col == 10);
    CHECK(ds[2].severity == Severity::Error);
    CHECK(ds[2].message == "'nope.h' file not found");

    CHECK(ds[3].file == fs::path(L"S:\\p\\src\\b.cpp"));
    CHECK(ds[3].line == 2);
    CHECK(ds[3].col == 5);
    CHECK(ds[3].severity == Severity::Note);
    CHECK(ds[3].message == "declared here");

    CHECK(ds[4].file == fs::path(L"S:\\p\\src\\d.cpp"));
    CHECK(ds[4].line == 7);
    CHECK(ds[4].col == 0);
    CHECK(ds[4].severity == Severity::Error);
    CHECK(ds[4].message == "expected ';'");

    CHECK(ds[5].file.empty());
    CHECK(ds[5].severity == Severity::Error);
    CHECK(ds[5].code == "clang-cl");
    CHECK(ds[5].message == "no input files");
}

TEST_CASE("compile_commands.json から探す") {
    const fs::path d = tempDir(L"cc");
    // 実際に CMake が書く形 (command は 1 本の文字列、引数に空白と \" を含む)
    write(d / L"b/compile_commands.json", R"json([
{"directory":"S:/p/b","command":"\"C:\\Program Files\\VC\\cl.exe\"  /nologo /TP -DS=\"\\\"a b\\\"\" -I\"S:\\p\\x y\" /O2 /FoCMakeFiles\\l.dir\\a.cpp.obj -c S:\\p\\src\\a.cpp","file":"S:/p/src/a.cpp","output":"x"},
{"directory":"S:/p/b","command":"cl.exe @rsp.txt -c S:\\p\\src\\b.cpp","file":"S:/p/src/b.cpp"},
{"directory":"S:/p/b","arguments":["cl.exe","-c","../other/c.cpp"],"file":"../other/c.cpp"}
])json");
    const fs::path b = d / L"b";

    auto a = project::findCompileCommand(b, L"s:\\P\\src\\A.cpp");
    REQUIRE(a);
    CHECK(a->args[0] == L"C:\\Program Files\\VC\\cl.exe");
    CHECK(std::find(a->args.begin(), a->args.end(), L"-DS=\"a b\"") != a->args.end());
    CHECK(std::find(a->args.begin(), a->args.end(), L"-IS:\\p\\x y") != a->args.end());
    CHECK(a->directory == fs::path(L"S:\\p\\b"));
    CHECK(a->file == fs::path(L"S:\\p\\src\\a.cpp"));

    auto c = project::findCompileCommand(b, L"S:\\p\\other\\c.cpp");  // directory からの相対
    REQUIRE(c);
    CHECK(c->args.size() == 3);

    auto h = project::findCompileCommand(b, L"S:\\p\\include\\b.h");  // 同名の .cpp (フォルダが違ってもよい)
    REQUIRE(h);
    CHECK(h->file.filename() == L"b.cpp");
    auto same = project::findCompileCommand(b, L"S:\\p\\other\\zzz.h");  // 同じフォルダ
    REQUIRE(same);
    CHECK(same->file.filename() == L"c.cpp");
    CHECK(!project::findCompileCommand(b, L"S:\\elsewhere\\q.h"));
    CHECK(!project::findCompileCommand(d / L"none", L"S:\\p\\src\\a.cpp"));
}

TEST_CASE("応答ファイルを展開する") {
    const fs::path d = tempDir(L"rsp");
    std::string dir = d.generic_string();
    write(d / L"args.rsp", "/O2 -DX=1\r\n\"-IS:\\a b\"");
    write(d / L"compile_commands.json",
          "[{\"directory\":\"" + dir + "\",\"command\":\"cl.exe @args.rsp -c S:\\\\p\\\\a.cpp\",\"file\":\"S:/p/a.cpp\"}]");
    const auto c = project::findCompileCommand(d, L"S:\\p\\a.cpp");
    REQUIRE(c);
    const std::vector<std::wstring> want{L"cl.exe", L"/O2", L"-DX=1", L"-IS:\\a b", L"-c", L"S:\\p\\a.cpp"};
    CHECK(c->args == want);
}

TEST_CASE("Emscripten の launchSpec (.html と .js)") {
    const fs::path d = tempDir(L"em-launch");
    const fs::path fakeNode = d / L"node.exe";
    write(fakeNode, "");

    project::Config cfg;
    cfg.id = "wasm-debug";
    cfg.name = "wasm-debug";
    cfg.toolchain = project::Toolchain::Emscripten;
    cfg.buildDir = d / L"build";

    const core::Environment env{{L"PATH", d.wstring()}};

    // .html ターゲットはブラウザで開く html パスを返す (exe は空)
    {
        project::detail::TargetInfo info;
        info.target.name = "app";
        info.target.type = "EXECUTABLE";
        info.target.artifact = cfg.buildDir / L"app.html";
        info.target.runnable = true;
        const auto spec = project::detail::buildLaunchSpec(info, cfg, d, L"cmake.exe", env);
        REQUIRE(spec);
        CHECK(spec->html == cfg.buildDir / L"app.html");
        CHECK(spec->exe.empty());
        CHECK(spec->cwd == cfg.buildDir);
    }

    // .js ターゲットは今までどおり node で動かす (html は空)
    {
        project::detail::TargetInfo info;
        info.target.name = "bh_test";
        info.target.type = "EXECUTABLE";
        info.target.artifact = cfg.buildDir / L"bh_test.js";
        info.target.runnable = true;
        const auto spec = project::detail::buildLaunchSpec(info, cfg, d, L"cmake.exe", env);
        REQUIRE(spec);
        CHECK(spec->html.empty());
        CHECK(spec->exe == fakeNode);
        REQUIRE(spec->args.size() == 1);
        CHECK(spec->args[0] == (cfg.buildDir / L"bh_test.js").wstring());
        CHECK(spec->cwd == cfg.buildDir);
    }
}
