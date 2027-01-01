// 同梱プラグイン vtune の定義 (plugins/vtune/plugin.json) と、計測の判断 (plugins/vtune/vtune_logic.h) の単体テスト
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "app/plugin_manifest.cpp"
#include "app/project_template.cpp"
#include "editor/file_text.cpp"
#include "vtune_logic.h"

#include <fstream>
#include <set>

#include <shellapi.h>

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
    for (const char* extra : {"open-last", "heat-last", "heat-clear"}) CHECK(std::ranges::count(ids, extra) == 1);
    CHECK(ids.size() == std::size(vtune::kAnalyses) + 3);
    fs::remove_all(tmp);
}

TEST_CASE("解析の表") {
    CHECK_FALSE(vtune::findAnalysis("hotspots")->elevate);
    CHECK_FALSE(vtune::findAnalysis("threading")->elevate);
    for (const char* id : {"memory-consumption", "io", "system-overview", "graphics-rendering", "gpu-offload", "npu"})
        CHECK_MESSAGE(vtune::findAnalysis(id) == nullptr, id);  // Linux 専用か、VTune が廃止した解析
    for (const char* id : {"performance-snapshot", "xpu-offload", "gpu-hotspots"}) CHECK_FALSE(vtune::findAnalysis(id)->elevate);
    for (const char* id : {"uarch-exploration", "memory-access", "hpc-performance", "anomaly-detection", "tsx-exploration", "tsx-hotspots", "sgx-hotspots"})
        CHECK_MESSAGE(vtune::findAnalysis(id)->elevate, id);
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

TEST_CASE("結果のフォルダーから解析の名前") {
    CHECK(vtune::analysisLabelOfResult(L"hotspots-20261220-021624") == "Hotspots");
    CHECK(vtune::analysisLabelOfResult(L"uarch-exploration-20261220-021624") == "Microarchitecture Exploration");
    CHECK(vtune::analysisLabelOfResult(L"tsx-hotspots-1") == "TSX Hotspots");
    CHECK(vtune::analysisLabelOfResult(L"hotspots").empty());
    CHECK(vtune::analysisLabelOfResult(L"r000hs").empty());
}

TEST_CASE("概要の CSV") {
    const std::wstring csv =
        L"Hierarchy Level\tMetric Name\tMetric Value\n"
        L"0\tElapsed Time\t0.539249\n"
        L"1\tTotal Thread Count\t5\n"
        L"0\tCollection and Platform Info\t\n"
        L"1\tOperating System\tMicrosoft Windows 11\n"
        L"x\tnot a row\t1\n"
        L"1\tCPU\t\t\n"
        L"2\tName\tRaptorlake-P\tfast\n"
        L"\n"
        L"1\tCannot perform\t \tYou can only run Hotspots\n";
    const auto rows = vtune::parseSummaryCsv(csv);
    REQUIRE(rows.size() == 7);
    CHECK(rows[0].level == 0);
    CHECK(rows[0].cells == std::vector<std::wstring>{L"Elapsed Time", L"0.539249"});
    CHECK(rows[2].cells == std::vector<std::wstring>{L"Collection and Platform Info"});  // 後ろの空は取る
    CHECK(rows[4].cells == std::vector<std::wstring>{L"CPU"});
    CHECK(rows[5].level == 2);
    CHECK(rows[5].cells.size() == 3);
    CHECK(rows[6].cells.size() == 3);  // 値が空白でも、説明は残る
    CHECK(vtune::parseSummaryCsv(L"").empty());
    CHECK(vtune::parseSummaryCsv(csv, 2).size() == 2);  // 行数の上限
    CHECK(vtune::summaryArgs(L"C:\\r\\hs", L"C:\\r\\hs.summary.csv") ==
          L"-report summary -result-dir \"C:\\r\\hs\" -format csv -report-output \"C:\\r\\hs.summary.csv\"");
}

TEST_CASE("Threading の待ち時間") {
    const std::wstring csv =
        L"Function\tSource File Path\tSource File\tSource Line\tCPU Time\tWait Time\tModule\n"
        L"work\tC:\\p\\w.cpp\tw.cpp\t7\t1.5\t\tw.exe\n"
        L"Thrd_join\tC:\\crt\\c.cpp\tc.cpp\t55\t\t0.5\tw.exe\n"
        L"idle\t\t\t\t\t0\tw.exe\n";
    const auto rows = vtune::parseHotspotsCsv(csv);
    REQUIRE(rows.size() == 2);  // CPU 時間も待ち時間もない行は飛ばす
    CHECK(rows[0].seconds == doctest::Approx(1.5));
    CHECK(rows[0].wait == 0.0);
    CHECK(rows[1].seconds == 0.0);
    CHECK(rows[1].wait == doctest::Approx(0.5));
    const auto fns = vtune::buildFunctions(rows, L"C:\\p");
    REQUIRE(fns.size() == 2);
    CHECK(fns[0].name == L"work");  // CPU 時間の長い順。待ち時間だけの関数はその後ろ
    CHECK(fns[1].name == L"Thrd_join");
    CHECK(fns[1].wait == doctest::Approx(0.5));
    CHECK(fns[1].fraction == 0.0);
    // 待ち時間だけの結果でも、関数の一覧は作れる
    const auto waitOnly = vtune::buildFunctions({rows[1]}, L"");
    CHECK(waitOnly.size() == 1);
    CHECK(vtune::parseHotspotsCsv(L"Function\tSource File Path\tSource Line\tModule\n").empty());  // 時間の列がなければ空

    // Anomaly Detection: CPU Time がなく、Hardware Event Count の列だけ。最初のイベントの回数を重みにする
    const std::wstring events =
        L"Function\tSource File Path\tSource Line\tHardware Event Count:CPU_CLK_UNHALTED.REF_TSC\tHardware Event Count:BR_INST_RETIRED.NEAR_TAKEN\tModule\n"
        L"busy\tC:\\p\\a.cpp\t4\t300\t5\tw.exe\n"
        L"idle\tC:\\p\\a.cpp\t9\t100\t7\tw.exe\n";
    const auto ev = vtune::parseHotspotsCsv(events);
    CHECK(ev.size() == 2);
    CHECK(ev[0].seconds == 300.0);
    CHECK(vtune::hotspotsEventName(events) == L"CPU_CLK_UNHALTED.REF_TSC");
    CHECK(vtune::hotspotsEventName(L"Function\tSource File Path\tSource Line\tCPU Time\n").empty());
}

TEST_CASE("レポートの引数") {
    CHECK(vtune::reportArgs(L"C:\\r\\hs", L"C:\\r\\hs.heat.csv") ==
          L"-report hotspots -result-dir \"C:\\r\\hs\" -group-by function,source-file-path,source-line -format csv -report-output \"C:\\r\\hs.heat.csv\"");
}

TEST_CASE("レポートの CSV を読む (実際の出力)") {
    // vtune -report hotspots -group-by function,source-file-path,source-line -format csv の出力。区切りはタブ
    const std::wstring csv =
        L"Function\tSource File Path\tSource File\tSource Line\tCPU Time\tCPU Time:Effective Time\tCPU Time:Spin Time\tCPU Time:Overhead Time\tModule\tFunction (Full)\tSource File\tStart Address\r\n"
        L"main\tC:\\p\\busy.cpp\tbusy.cpp\t4\t2.808756\t2.8\t0.0\t0.0\tbusy.exe\tmain\tbusy.cpp\t0x1\r\n"
        L"main\tC:\\p\\busy.cpp\tbusy.cpp\t5\t0,5\t0.5\t0.0\t0.0\tbusy.exe\tmain\tbusy.cpp\t0x1\r\n"  // 小数点がカンマ
        L"f\t\tunknown\t7\t1.0\t1\t0\t0\tm.dll\tf\tx\t0x2\r\n"                                         // ファイルが空 → 行が分からない (0)
        L"g\tC:\\p\\busy.cpp\tbusy.cpp\t0\t1.0\t1\t0\t0\tbusy.exe\tg\tx\t0x3\r\n"                // 行が 0 → 行が分からない
        L"GetTextExtentPoint32W\t[Unknown]\t[Unknown source file]\t[Unknown]\t1.5\t1.5\t0\t0\tGDI32.dll\tGetTextExtentPoint32W\t[Unknown]\t0x4\r\n"  // VTune の実際の出力
        L"h\tC:\\p\\busy.cpp\tbusy.cpp\t9\t0.0\t0\t0\t0\tbusy.exe\th\tx\t0x5\r\n"                // 時間が 0 → 飛ばす
        L"h\tC:\\p\\busy.cpp\tbusy.cpp\t9\tabc\t0\t0\t0\tbusy.exe\th\tx\t0x5\r\n"                // 時間が数でない → 飛ばす
        L"short\trow\r\n";
    const auto rows = vtune::parseHotspotsCsv(csv);
    REQUIRE(rows.size() == 5);
    for (size_t i = 2; i < 5; ++i) CHECK(rows[i].line == 0);  // 行が分からない行も、全体の時間には数える
    CHECK(vtune::totalSeconds(rows) == doctest::Approx(2.808756 + 0.5 + 1.0 + 1.0 + 1.5));
    CHECK(rows[0].file == L"C:\\p\\busy.cpp");
    CHECK(rows[0].function == L"main");
    CHECK(rows[0].module == L"busy.exe");
    CHECK(rows[0].line == 4);
    CHECK(rows[0].seconds == doctest::Approx(2.808756));
    CHECK(rows[1].line == 5);
    CHECK(rows[1].seconds == doctest::Approx(0.5));
    CHECK(rows[4].function == L"GetTextExtentPoint32W");
    CHECK(rows[4].module == L"GDI32.dll");

    CHECK(vtune::parseHotspotsCsv(L"\xFEFF" + csv).size() == 5);  // BOM つき
    CHECK(vtune::parseHotspotsCsv(L"Source File\tSource Line\tCPU Time\r\nbusy.cpp\t4\t1.0\r\n").empty());  // フルパスの列がない
    // 関数とモジュールの列がなくても読める (関数名は空)
    const auto old = vtune::parseHotspotsCsv(L"Source File Path\tSource Line\tCPU Time\r\nC:\\p\\a.cpp\t4\t1.0\r\n");
    REQUIRE(old.size() == 1);
    CHECK(old[0].function.empty());
    CHECK(vtune::parseHotspotsCsv(L"").empty());
}

TEST_CASE("行が分からない処理は、全体の時間と内訳に数え、色には出さない") {
    const std::vector<vtune::HotLine> in = {{L"C:\\p\\a.cpp", 10, 1.0, L"f", L"a.exe"}, {L"C:\\sdk\\x.cpp", 3, 2.0, L"g", L"a.exe"}, {L"[Unknown]", 0, 7.0, L"h", L"d.dll"}};
    const auto split = vtune::splitSeconds(in, L"C:\\p");
    CHECK(split.project == doctest::Approx(1.0));
    CHECK(split.outside == doctest::Approx(2.0));
    CHECK(split.unknown == doctest::Approx(7.0));
    CHECK(vtune::totalSeconds(in) == doctest::Approx(10.0));
    const auto heat = vtune::buildHeat(in, L"C:\\p");
    REQUIRE(heat.size() == 1);
    CHECK(heat[0].lines.size() == 1);
    CHECK(vtune::splitSeconds(in, L"").project == doctest::Approx(3.0));  // プロジェクトの場所が分からなければ、行の分かるものは全部
}

TEST_CASE("関数ごと、長い順 (pdb のない DLL の関数も含む)") {
    const std::vector<vtune::HotLine> in = {
        {L"C:\\p\\a.cpp", 10, 4.0, L"hot", L"a.exe"}, {L"C:\\p\\a.cpp", 11, 1.0, L"hot", L"a.exe"},  // hot: 5.0 秒
        {L"[Unknown]", 0, 3.0, L"GetTextExtentPoint32W", L"GDI32.dll"},                                      // 行なし
        {L"[Unknown]", 0, 1.0, L"func@0x1", L"d2d1.dll"},     {L"[Unknown]", 0, 0.5, L"func@0x1", L"other.dll"},  // 同じ名前でもモジュールが違う
        {L"C:\\sdk\\x.hpp", 5, 0.5, L"inl", L"a.exe"}};           // プロジェクトの外のソース
    const auto f = vtune::buildFunctions(in, L"C:\\p");
    REQUIRE(f.size() == 5);
    CHECK(f[0].name == L"hot");
    CHECK(f[0].seconds == doctest::Approx(5.0));
    CHECK(f[0].fraction == doctest::Approx(5.0 / 10.0));
    CHECK(f[0].inProject);
    REQUIRE(f[0].rows.size() == 2);
    CHECK(f[0].rows[0].line == 10);  // 長い順
    CHECK(f[0].rows[0].fraction == doctest::Approx(0.4));
    CHECK(f[1].name == L"GetTextExtentPoint32W");
    CHECK(f[1].module == L"GDI32.dll");
    CHECK_FALSE(f[1].inProject);
    CHECK(f[1].rows.empty());
    CHECK(f[2].name == L"func@0x1");  // d2d1.dll の 1.0 秒
    CHECK(f[2].module == L"d2d1.dll");
    CHECK(f[3].module == L"other.dll");
    CHECK_FALSE(f[4].inProject);  // プロジェクトの外のソースだけ
    CHECK(f[4].rows.size() == 1);
    CHECK(vtune::buildFunctions({}, L"C:\\p").empty());
    CHECK(vtune::buildFunctions(in, L"C:\\p", 2).size() == 2);            // 関数の上限
    CHECK(vtune::buildFunctions(in, L"C:\\p", 300, 1)[0].rows.size() == 1);  // 行の上限
}

TEST_CASE("熱量の色") {
    CHECK(vtune::heatColor(1) == 0x4A3E22);
    CHECK(vtune::heatColor(10) == 0x9A3024);
    CHECK(vtune::heatColor(0) == vtune::heatColor(1));    // 範囲外は端に丸める
    CHECK(vtune::heatColor(99) == vtune::heatColor(10));
    for (int l = 2; l <= 10; ++l) CHECK((vtune::heatColor(l) >> 16) > (vtune::heatColor(l - 1) >> 16));  // 濃くなるほど赤い
    std::set<uint32_t> distinct;
    for (int l = 1; l <= 10; ++l) distinct.insert(vtune::heatColor(l));
    CHECK(distinct.size() == 10);  // エディタの背景色の枠 (10 色) にちょうど入る
}

TEST_CASE("パスが中にあるか") {
    CHECK(vtune::isUnder(L"C:\\Proj\\src\\a.cpp", L"c:/proj"));
    CHECK(vtune::isUnder(L"C:\\proj\\a.cpp", L"C:\\proj\\"));
    CHECK_FALSE(vtune::isUnder(L"C:\\project\\a.cpp", L"C:\\proj"));  // 名前の途中までの一致は違う
    CHECK_FALSE(vtune::isUnder(L"C:\\proj", L"C:\\proj"));
    CHECK_FALSE(vtune::isUnder(L"C:\\x\\a.cpp", L""));
}

TEST_CASE("行別の時間から、ファイルごとの色を作る") {
    const std::vector<vtune::HotLine> in = {{L"C:\\p\\a.cpp", 10, 4.0},   // 一番熱い
                                            {L"C:\\p\\a.cpp", 11, 1.0},   // 25%
                                            {L"c:/p/A.cpp", 10, 0.0001},     // 同じファイルの同じ行は足す (区切りと大文字小文字は区別しない)
                                            {L"C:\\p\\a.cpp", 12, 0.04},  // 1% → 付けない
                                            {L"C:\\p\\b.cpp", 3, 0.5},
                                            {L"C:\\Program Files\\vc\\vector", 99, 9.0}};  // プロジェクトの外
    const auto heat = vtune::buildHeat(in, L"C:\\p");
    REQUIRE(heat.size() == 2);
    REQUIRE(heat[0].file == L"C:\\p\\a.cpp");
    REQUIRE(heat[0].lines.size() == 2);
    CHECK(heat[0].lines[0] == std::pair<int, uint32_t>{10, vtune::heatColor(10)});  // 一番熱い → 10 段階目
    CHECK(heat[0].lines[1] == std::pair<int, uint32_t>{11, vtune::heatColor(5)});   // 25% → sqrt = 0.5 → 5 段階目
    CHECK(heat[1].file == L"C:\\p\\b.cpp");
    CHECK(heat[1].lines[0].second == vtune::heatColor(4));  // 0.5 / 4 = 12.5% → sqrt = 0.35 → 4 段階目

    // プロジェクトの外を含めると、外の行が一番熱い基準になる
    const auto all = vtune::buildHeat(in, L"");
    CHECK(all.size() == 3);

    CHECK(vtune::buildHeat({}, L"C:\\p").empty());
    CHECK(vtune::buildHeat({{L"C:\\x\\a.cpp", 1, 1.0}}, L"C:\\p").empty());  // 全部外
}

TEST_CASE("引用符: 末尾の \\ で次の引数とつながらない") {
    CHECK(vtune::quoted(L"C:\\a\\b") == L"\"C:\\a\\b\"");
    CHECK(vtune::quoted(L"C:\\") == L"\"C:\\\\\"");
    const std::wstring line = L"x.exe -source-search-dir " + vtune::quoted(L"D:\\") + L" -- " + vtune::quoted(L"D:\\a.exe");
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(line.c_str(), &argc);
    REQUIRE(argv);
    REQUIRE(argc == 5);
    CHECK(std::wstring(argv[2]) == L"D:\\");
    CHECK(std::wstring(argv[4]) == L"D:\\a.exe");
    LocalFree(argv);
}

TEST_CASE("デバッグ情報のパス: ネットワーク、デバイス、相対は読まない") {
    CHECK(vtune::safeSourcePath(L"C:\\src\\a.cpp", L"C:\\p"));
    CHECK(vtune::safeSourcePath(L"d:/src/a.cpp", L""));
    for (const wchar_t* bad : {L"\\\\host.invalid\\share\\a.cpp", L"//host.invalid/share/a.cpp", L"\\\\?\\C:\\a.cpp", L"\\\\.\\pipe\\x",
                               L"\\??\\UNC\\host.invalid\\a", L"a.cpp", L"..\\a.cpp", L"\\src\\a.cpp", L"C:a.cpp", L"C:\\a.cpp:stream",
                               L"[Unknown]", L""})
        CHECK_FALSE(vtune::safeSourcePath(bad, L"C:\\p"));
    // プロジェクトがネットワークの上にあるときは、その中だけ
    const std::wstring unc = L"\\\\server.invalid\\share\\proj";
    CHECK(vtune::safeSourcePath(unc + L"\\a.cpp", unc));
    CHECK_FALSE(vtune::safeSourcePath(unc + L"\\..\\x\\a.cpp", unc));
    CHECK_FALSE(vtune::safeSourcePath(L"\\\\host.invalid\\share\\a.cpp", unc));
}

TEST_CASE("vtune.exe を探すフォルダー: 相対とプロジェクトの中は除く") {
    const auto d = vtune::searchDirs(L".;;bin;C:\\p;C:\\P\\build;\"C:\\tools\\vtune\";\\x;C:\\p2", L"C:\\p");
    REQUIRE(d.size() == 2);
    CHECK(d[0] == L"C:\\tools\\vtune");
    CHECK(d[1] == L"C:\\p2");
    CHECK(vtune::searchDirs(L"", L"C:\\p").empty());
}

TEST_CASE("CSV の上限: 長すぎる名前、多すぎる欄、数でない値") {
    const std::wstring name(5000, L'f');
    const std::wstring csv = L"Function\tSource File Path\tSource Line\tCPU Time\n" + name + L"\tC:\\a.cpp\t1e300\t1.0\n" +
                             L"g\tC:\\a.cpp\t1\tnan\nh\tC:\\a.cpp\t1\tinf\n";
    const auto rows = vtune::parseHotspotsCsv(csv);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].function.size() == vtune::kMaxNameLength);
    CHECK(rows[0].line == 0);  // 大きすぎる行番号は「行が分からない」
    std::wstring summary = L"0\tname";
    for (int i = 0; i < 100; ++i) summary += L"\tv";
    const auto s = vtune::parseSummaryCsv(summary + L"\n0\t" + name);
    REQUIRE(s.size() == 2);
    CHECK(s[0].cells.size() == vtune::kMaxSummaryCells);
    CHECK(s[1].cells[0].size() == vtune::kMaxNameLength);
}
