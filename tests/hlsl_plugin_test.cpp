// 同梱プラグイン hlsl の単体テスト。定義 (plugins/hlsl/plugin.json) と、DXC の出力から診断への変換 (plugins/hlsl/hlsl_check.h)
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include <fstream>
#include <set>
#include <sstream>

#include "app/plugin_manifest.cpp"
#include "app/project_template.cpp"
#include "editor/file_text.cpp"

#include "../plugins/hlsl/hlsl_check.h"

using namespace app;
namespace fs = std::filesystem;

namespace {
fs::path manifestPath() { return fs::path(__FILE__).parent_path().parent_path() / L"plugins" / L"hlsl" / L"plugin.json"; }
}  // namespace

TEST_CASE("同梱プラグイン hlsl の定義") {
    project::Problem prob;
    const auto m = loadPluginManifest(manifestPath(), &prob);
    REQUIRE_MESSAGE(m.has_value(), prob.title);
    REQUIRE(m->languages.size() == 2);
    CHECK(m->languages[0].keywords == m->languages[1].keywords);
    std::istringstream in(m->languages[0].keywords[0]);
    std::set<std::string> words;
    size_t count = 0;
    for (std::string w; in >> w; ++count) words.insert(w);
    CHECK(words.size() == count);  // 重複がない
    for (const char* w : {"cbuffer", "float4", "float4x4", "min16float", "SV_Position", "SV_Target", "TEXCOORD0", "numthreads", "Texture2D", "saturate", "lerp", "register"})
        CHECK_MESSAGE(words.contains(w), w);
    for (const char* w : {"color", "position", "uv", "input", "output", "normal"}) CHECK_MESSAGE(!words.contains(w), w);

    editor::setPluginLanguages(m->languages);
    for (const wchar_t* f : {L"a.hlsl", L"a.hlsli", L"A.FX"}) CHECK(editor::languageIdOf(fs::path(f)) == "hlsl");
    for (const wchar_t* f : {L"a.usf", L"a.ush"}) CHECK(editor::languageIdOf(fs::path(f)) == "hlsl-unreal");
    editor::setPluginLanguages({});
    // Unreal のシェーダーは検査しない: 言語サーバーにつながない
    REQUIRE(m->languageServers.size() == 1);
    CHECK(m->languageServers[0].languages == std::vector<std::string>{"hlsl"});
}

TEST_CASE("検査するのは .hlsl と .fx") {
    CHECK(hlsl::isChecked(L"C:/a/x.hlsl"));
    CHECK(hlsl::isChecked(L"C:/a/x.FX"));
    CHECK_FALSE(hlsl::isChecked(L"C:/a/x.hlsli"));
}

TEST_CASE("DXC の引数") {
    const auto has = [](const std::vector<std::wstring>& v, const wchar_t* s) { return std::ranges::find(v, s) != v.end(); };
    const auto def = hlsl::arguments(L"C:\\p\\a.hlsl", L"C:\\t\\s.hlsl", {});
    CHECK(has(def, L"lib_6_8"));
    CHECK(has(def, L"C:\\p"));
    CHECK(def.back() == L"C:\\t\\s.hlsl");
    const auto flags = hlsl::parseFlags("\xEF\xBB\xBF# comment\r\n-Tps_6_0\r\n\r\n  -E  \r\nmain\r\n-DNAME=a b");
    CHECK(flags == std::vector<std::wstring>{L"-Tps_6_0", L"-E", L"main", L"-DNAME=a b"});
    CHECK_FALSE(has(hlsl::arguments(L"C:\\p\\a.hlsl", L"C:\\t\\s.hlsl", flags), L"lib_6_8"));
}

TEST_CASE("dxc_flags.txt: ファイルを書くオプションは通さない") {
    using V = std::vector<std::wstring>;
    // - と /、値が続く形と次の行の形
    for (const wchar_t* name : {L"Fo", L"Fc", L"Fd", L"Fe", L"Fh", L"Fi", L"Fre", L"Frs", L"Fsh", L"MF"}) {
        for (const wchar_t* prefix : {L"-", L"/"}) {
            const std::wstring opt = std::wstring(prefix) + name;
            CHECK(hlsl::filterFlags({opt, L"out.bin", L"-DA"}).flags == V{L"-DA"});
            CHECK(hlsl::filterFlags({opt, L"out.bin"}).ignored == V{opt});
            CHECK(hlsl::filterFlags({opt + L"out.bin", L"-DA"}).flags == V{L"-DA"});
            CHECK(hlsl::filterFlags({opt + L" out.bin"}).flags.empty());
        }
    }
    for (const wchar_t* line : {L"-P", L"/P", L"-Po", L"-MD", L"-M", L"-ftime-trace=t.json", L"-getprivate", L"--", L"--Fo", L"-Odump", L"-dumpbin",
                                L"-link", L"-unknown", L"other.hlsl", L"-", L"@args.rsp"}) {
        CHECK_MESSAGE(hlsl::filterFlags({line}).flags.empty(), core::toUtf8(line));
    }
    // 落としたオプションの値は、オプションにも入力ファイルにもならない
    CHECK(hlsl::filterFlags({L"-Fo", L"-DA", L"-DB"}).flags == V{L"-DB"});
    // 通すオプションの値にオプションは書けない。値が足りなければ、後ろの入力ファイルを取らせないように落とす
    CHECK(hlsl::filterFlags({L"-D", L"-Fo", L"x"}).flags.empty());
    CHECK(hlsl::filterFlags({L"-fvk-b-shift", L"1", L"/Fo", L"x"}).flags.empty());
    CHECK(hlsl::filterFlags({L"-E"}).flags.empty());
    CHECK(hlsl::filterFlags({std::wstring(L"-I\0x", 4)}).flags.empty());
}

TEST_CASE("dxc_flags.txt: 共有フォルダーとデバイスの -I は通さない") {
    for (const wchar_t* path : {L"\\\\server\\share", L"//server/share", L"\\/server\\share", L"/\\server", L"\\\\?\\C:\\x", L"\\\\.\\pipe\\x",
                                L"\\??\\UNC\\server\\share", L"\"\\\\server\\share\""}) {
        for (const wchar_t* prefix : {L"-I", L"/I", L"-I "}) CHECK_MESSAGE(hlsl::filterFlags({prefix + std::wstring(path)}).flags.empty(), core::toUtf8(path));
        const auto f = hlsl::filterFlags({L"-I", path});
        CHECK_MESSAGE(f.flags.empty(), core::toUtf8(path));
        CHECK(f.ignored.size() == 1);
    }
}

TEST_CASE("dxc_flags.txt: 検査に使うオプションはそのまま通す") {
    const std::vector<std::wstring> flags{L"-Ishaders/include", L"-DUSE_FOG=1", L"-HV", L"2018", L"/T", L"ps_6_2", L"-E", L"main", L"-T ps_6_0",
                                          L"-I", L"C:\\other\\include", L"-I", L"..\\up", L"/Imy dir", L"-D", L"A=//x", L"-WX", L"-Wno-conversion",
                                          L"-O3", L"-Od", L"-Zpr", L"-Gis", L"-enable-16bit-types", L"-spirv", L"-fspv-target-env=vulkan1.3",
                                          L"-fvk-use-dx-layout", L"-fvk-b-shift", L"1", L"0", L"-fvk-bind-register", L"t0", L"0", L"1", L"0"};
    const auto f = hlsl::filterFlags(flags);
    CHECK(f.flags == flags);
    CHECK(f.ignored.empty());
}

TEST_CASE("dxc_flags.txt: 使わなかったものを警告にする") {
    const fs::path t = fs::temp_directory_path() / (L"presto_hlsl_flags_" + std::to_wstring(GetCurrentProcessId()) + L".txt");
    std::ofstream(t, std::ios::binary) << "-DX\n-Fo\nout.bin\n-P\n";
    auto f = hlsl::loadFlags(t);
    CHECK(f.args == std::vector<std::wstring>{L"-DX"});
    CHECK(f.warning == "dxc_flags.txt の -Fo、-P は無視しました (検査に使うオプションと手元のフォルダーだけを渡します)");
    std::ofstream(t, std::ios::binary) << "-DX\n";
    CHECK(hlsl::loadFlags(t).warning.empty());
    std::ofstream(t, std::ios::binary) << std::string(hlsl::kMaxFlagsBytes + 1, '#');
    f = hlsl::loadFlags(t);
    CHECK(f.args.empty());
    CHECK_FALSE(f.warning.empty());
    std::error_code ec;
    fs::remove(t, ec);
}

TEST_CASE("dxc_flags.txt は root まで上に探す") {
    const fs::path t = fs::temp_directory_path() / (L"presto_hlsl_test_" + std::to_wstring(GetCurrentProcessId()));
    fs::create_directories(t / L"root/a/b");
    std::ofstream(t / L"dxc_flags.txt") << "outside";
    CHECK(hlsl::findFlagsFile(t / L"root/a/b/x.hlsl", t / L"root").empty());
    std::ofstream(t / L"root/dxc_flags.txt") << "-DX";
    CHECK(core::samePath(hlsl::findFlagsFile(t / L"root/a/b/x.hlsl", t / L"root"), t / L"root/dxc_flags.txt"));
    std::ofstream(t / L"root/a/dxc_flags.txt") << "-DY";
    CHECK(core::samePath(hlsl::findFlagsFile(t / L"root/a/b/x.hlsl", t / L"root"), t / L"root/a/dxc_flags.txt"));
    std::error_code ec;
    fs::remove_all(t, ec);
}

TEST_CASE("DXC の出力を診断にする") {
    const auto d = hlsl::parseOutput(
        "In file included from C:\\t\\mid.hlsli:2:\r\n"
        "In file included from C:\\t\\s.hlsl:4:\r\n"
        "C:\\p\\common.hlsli:3:11: error: use of undeclared identifier 'x'\r\n"
        "float x = y;\r\n          ^\r\n"
        "C:\\p\\common.hlsli:9:1: warning: only a warning\r\n"
        "C:\\t\\s.hlsl:7:32: error: expected ': error: '\r\n"
        "C:/t/s.hlsl:8:2: warning: implicit truncation of vector type [-Wconversion]\r\n"
        "C:\\t\\s.hlsl:9:10: fatal error: 'none.hlsli' file not found\r\n"
        "C:\\t\\s.hlsl:1:1: note: declared here\r\n",
        L"C:\\t\\s.hlsl");
    REQUIRE(d.size() == 4);
    CHECK(d[0].line == 3);  // 取り込んだ行
    CHECK(d[0].message == "common.hlsli:3: use of undeclared identifier 'x'");
    CHECK(d[1].line == 6);
    CHECK(d[1].col == 31);
    CHECK(d[2].severity == 2);
    CHECK(d[3].line == 8);
    CHECK(d[3].message == "'none.hlsli' file not found");
    CHECK(hlsl::parseOutput("", L"C:\\t\\s.hlsl").empty());
}
