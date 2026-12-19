// 同梱プラグイン vtune の定義 (plugins/vtune/plugin.json) と、計測の判断 (plugins/vtune/vtune_logic.h) の単体テスト
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "app/plugin_manifest.cpp"
#include "app/project_template.cpp"
#include "editor/file_text.cpp"
#include "vtune_logic.h"

#include <fstream>

using namespace app;
namespace fs = std::filesystem;

namespace {

fs::path manifestPath() { return fs::path(__FILE__).parent_path().parent_path() / L"plugins" / L"vtune" / L"plugin.json"; }

presto::Json parse(const char* text) {
    presto::Json j;
    REQUIRE(presto::parseJson(text, j));
    return j;
}

}  // namespace

TEST_CASE("同梱プラグイン vtune の定義") {
    REQUIRE(fs::exists(manifestPath()));
    // exe はパッケージ作成のときに bin/ へ置かれるので、ここでは定義の写しと空の exe を一時フォルダーに置いて読む
    const fs::path tmp = fs::temp_directory_path() / L"presto_vtune_plugin_test";
    fs::remove_all(tmp);
    fs::create_directories(tmp / L"bin");
    fs::copy_file(manifestPath(), tmp / L"plugin.json");
    std::ofstream(tmp / L"bin" / L"presto-vtune.exe").put('\0');
    project::Problem prob;
    const auto m = loadPluginManifest(tmp / L"plugin.json", &prob);
    REQUIRE_MESSAGE(m.has_value(), prob.title);
    CHECK(m->name == "vtune");
    CHECK(m->exe.filename() == L"presto-vtune.exe");

    // メニューの項目は、解析の表と「前回の結果を開く」に過不足なく対応する
    std::vector<std::string> ids;
    for (const auto& c : m->commands) ids.push_back(c.id);
    for (const auto& a : vtune::kAnalyses) CHECK_MESSAGE(std::ranges::count(ids, std::string(a.commandId)) == 1, a.commandId);
    CHECK(std::ranges::count(ids, "open-last") == 1);
    CHECK(ids.size() == std::size(vtune::kAnalyses) + 1);
    fs::remove_all(tmp);
}

TEST_CASE("解析の表") {
    CHECK_FALSE(vtune::findAnalysis("hotspots")->elevate);
    CHECK_FALSE(vtune::findAnalysis("threading")->elevate);
    CHECK(vtune::findAnalysis("memory-consumption") == nullptr);  // Windows のネイティブでは使えない解析
    CHECK(vtune::findAnalysis("uarch-exploration")->elevate);
    CHECK(vtune::findAnalysis("nothing") == nullptr);
}

TEST_CASE("計測する exe を選ぶ") {
    const auto t = parse(R"({"selectedTarget":"app","targets":[
        {"name":"lib","type":"static","artifact":"C:/b/lib.lib","runnable":false},
        {"name":"tool","type":"exe","artifact":"C:/b/tool.exe","runnable":true},
        {"name":"app","type":"exe","artifact":"C:/b/APP.EXE","runnable":true}]})");
    // 選んでいる対象が実行できる exe ならそれ
    CHECK(vtune::pickTarget(t)->name == "app");

    // 選んでいる対象が exe でなければ、最初の実行できる exe
    const auto lib = parse(R"({"selectedTarget":"lib","targets":[
        {"name":"lib","type":"static","artifact":"C:/b/lib.lib","runnable":false},
        {"name":"tool","type":"exe","artifact":"C:/b/tool.exe","runnable":true}]})");
    CHECK(vtune::pickTarget(lib)->name == "tool");

    // 実行できる exe がなければ何も選ばない
    CHECK_FALSE(vtune::pickTarget(parse(R"({"targets":[{"name":"x","artifact":"x.dll","runnable":true}]})")).has_value());
    CHECK_FALSE(vtune::pickTarget(parse(R"({"hasProject":false})")).has_value());
}

TEST_CASE("vtune の引数") {
    vtune::CollectPaths p{L"C:\\Program Files (x86)\\Intel\\oneAPI\\vtune\\latest\\bin64\\vtune.exe", L"C:\\my app\\a.exe",
                          L"C:\\r\\hotspots-1", L"C:\\my app", L"C:\\src"};
    const auto* a = vtune::findAnalysis("hotspots");
    CHECK(vtune::collectArgs(*a, p) ==
          L"-collect hotspots -result-dir \"C:\\r\\hotspots-1\" -app-working-dir \"C:\\my app\" -search-dir \"C:\\my app\" "
          L"-source-search-dir \"C:\\src\" -- \"C:\\my app\\a.exe\"");

    // cmd.exe 経由: 全体を " で包み、失敗したときだけ待つ
    const std::wstring cmd = vtune::cmdParameters(*a, p);
    CHECK(cmd.starts_with(L"/d /s /c \"\"C:\\Program Files (x86)"));
    CHECK(cmd.find(L"|| (echo.") != std::wstring::npos);
    CHECK(cmd.ends_with(L"exit /b 1)\""));

    CHECK(vtune::unsafeForCmd(L"C:\\100%\\a.exe"));
    CHECK_FALSE(vtune::unsafeForCmd(L"C:\\my app\\a.exe"));
}

TEST_CASE("失敗の理由を VTune の出力から取り出す") {
    // 実際の出力 (サンプリングドライバーがないとき)。Error の行だけを取り、先頭の "vtune: Error:" は省く
    const std::string log =
        "vtune: Error:  Cannot enable Hardware Event-Based Sampling or Hardware Tracing. Please check the following:\r\n"
        "        \r\n"
        "           * Check that the Sampling Driver is loaded.\r\n"
        "           * Run the product as administrator to collect hardware events.\r\n";
    CHECK(vtune::failureReason(log) == "Cannot enable Hardware Event-Based Sampling or Hardware Tracing. Please check the following:");

    // Error の行がなければ、最後の空でない行
    CHECK(vtune::failureReason("collecting\nsomething stopped\n\n") == "something stopped");
    CHECK(vtune::failureReason("").empty());

    // 3 行まで。ASCII 以外は ? にする (通知は UTF-8 の JSON)
    CHECK(vtune::failureReason("Error: a\nError: b\nError: c\nError: d\n") == "Error: a / Error: b / Error: c");
    CHECK(vtune::failureReason("Error: \xE3\x81\x82\n") == "Error: ???");
    CHECK(vtune::failureReason(std::string(1000, 'x') + " error").size() <= 300);
}

TEST_CASE("昇格して動かす呼び出しが受け付けるパス") {
    CHECK(vtune::looksLikeResultsPath(L"C:\\Users\\a\\AppData\\Local\\wheatBread1306\\PrestoIDE\\vtune\\app\\hotspots-1.log"));
    CHECK(vtune::looksLikeResultsPath(L"C:\\x\\WHEATBREAD1306\\prestoide\\VTUNE\\r"));
    CHECK_FALSE(vtune::looksLikeResultsPath(L"C:\\Windows\\evil.log"));
    CHECK_FALSE(vtune::looksLikeResultsPath(L"C:\\wheatBread1306\\vtune\\PrestoIDE\\x.log"));  // 順番が違う
    CHECK_FALSE(vtune::looksLikeResultsPath(L"C:\\wheatBread1306\\PrestoIDE\\vtune\\..\\..\\x.log"));  // .. で抜ける

    CHECK(vtune::isVtuneExe(L"C:\\Program Files\\Intel\\vtune\\bin64\\VTUNE.EXE"));
    CHECK_FALSE(vtune::isVtuneExe(L"C:\\Windows\\System32\\cmd.exe"));
    CHECK_FALSE(vtune::isVtuneExe(L"vtune.exe"));  // 相対パスは受けない
}
