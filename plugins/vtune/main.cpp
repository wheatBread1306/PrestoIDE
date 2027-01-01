// VTune プラグイン: ビルドした exe を Intel VTune Profiler で計測し、結果を VTune GUI で開く。
// Hotspots は、結果を自前の画面 (WebView2。関数ごと、CPU 時間の長い順) で見せ、行別の CPU 時間をエディタの行の背景色にも出す。
// 画面の行をクリックするとエディタでその行を開く。VTune の画面は、「VTune で開く」を押したときだけ開く (勝手には開かない)。
// 画面のタブを閉じるとプラグインが止まり、色も消える。
// ほかの解析は、これまでどおり VTune の画面で開く。PrestoIDE 本体は通常権限のまま動く。
// 管理者権限が要る解析は、このプラグイン自身を --elevated-run で runas 起動し、昇格した側が vtune.exe を動かす (UAC の確認が出る)。
// 昇格するのはその実行だけで、PrestoIDE とこのプラグイン本体は通常権限のまま。
#include <windows.h>
#include <shellapi.h>
#include <wrl/client.h>
#include <wrl/event.h>

#include "WebView2.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "presto_plugin.h"
#include "vtune_logic.h"

namespace fs = std::filesystem;
using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT kMsgRpc = WM_APP + 1;
constexpr UINT kMsgDone = WM_APP + 2;
constexpr UINT kMsgHeat = WM_APP + 3;

struct Finished {
    fs::path resultDir;
    std::string label;
    DWORD exitCode = 0;
    fs::path logPath;  // 昇格して動かしたときの VTune の出力。失敗の理由を取り出す
};

struct HeatResult {  // 行の色を作る仕事の結果 (別スレッドから UI スレッドへ渡す)
    std::vector<vtune::FileHeat> files;    // エディタの行の色
    std::vector<vtune::HotFunction> functions;  // 結果画面に出すもの (取れない解析では空)
    std::vector<vtune::SummaryRow> summary;     // 概要 (どの解析でも取れる)
    std::wstring root;
    double total = 0.0;                    // 計測全体の CPU 時間 (unit が空でなければ、イベントの回数)
    std::string unit;                      // 時間でなくイベントの回数で出すときの、イベントの名前
    vtune::TimeSplit split;                // その内訳
    std::string error;  // 空でなければ失敗
};

struct ResultView {  // 結果画面 (WebView2)。エディタのタブに埋め込む
    HWND wnd = nullptr;
    ComPtr<ICoreWebView2Controller> controller;
    ComPtr<ICoreWebView2> web;
    bool attached = false;
    bool pageReady = false;     // ページが「準備できた」と知らせてきた
    std::wstring pageJson;      // 最後に送るデータ (ページの準備ができたら送る)
    std::set<std::wstring> files;  // 画面から開いてよいファイル (小文字・スラッシュ区切り)
};

struct App {
    HWND hwnd = nullptr;
    presto::Plugin plugin;
    bool running = false;  // 計測中。同時には 1 つだけ
    bool heatBusy = false;  // 行の色を作っている最中
    bool colorsOn = false;
    fs::path guiExe;
    fs::path lastResult;
    std::vector<vtune::FileHeat> lastHeat;
    HINSTANCE inst = nullptr;
    ResultView view;
};

std::wstring toWide(const std::string& utf8) {
    if (utf8.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), n);
    return out;
}

std::string toUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

// VTune の出力は、UTF-8 のことも、地域の文字コード (日本語の Windows なら CP932) のこともある。UTF-8 として読めればそれ、だめなら地域のもの
std::wstring toWideAuto(const std::string& bytes) {
    if (bytes.empty()) return {};
    for (const UINT cp : {static_cast<UINT>(CP_UTF8), static_cast<UINT>(CP_ACP)}) {
        const DWORD flags = cp == CP_UTF8 ? MB_ERR_INVALID_CHARS : 0;
        const int n = MultiByteToWideChar(cp, flags, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
        if (n <= 0) continue;
        std::wstring out(static_cast<size_t>(n), L'\0');
        MultiByteToWideChar(cp, flags, bytes.data(), static_cast<int>(bytes.size()), out.data(), n);
        return out;
    }
    return {};
}

constexpr uintmax_t kMaxReportBytes = 256u * 1024 * 1024;  // VTune の出力
constexpr uintmax_t kMaxSourceBytes = 8u * 1024 * 1024;    // ソース 1 つ

// ふつうのファイルで、大きさが max までのものだけ読む。それ以外は空
std::string readFile(const fs::path& p, uintmax_t max = kMaxReportBytes) {
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) return {};
    const uintmax_t size = fs::file_size(p, ec);
    if (ec || size > max) return {};
    std::ifstream in(p, std::ios::binary);
    std::string s(static_cast<size_t>(size), '\0');
    in.read(s.data(), static_cast<std::streamsize>(s.size()));
    s.resize(static_cast<size_t>(in.gcount()));
    return s;
}

// コマンドを画面なしで動かし、出力 (標準出力と標準エラー) をログに書いて、終了コードを返す。
// ログを作れなければ 3、起動できなければ 4 (理由をログに書く)。
// newLog: 昇格しているとき。あるファイル (リンクを含む) は上書きしない
DWORD runHidden(const std::wstring& commandLine, const std::wstring& workDir, const fs::path& logPath, bool newLog = false) {
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE log = CreateFileW(logPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, newLog ? CREATE_NEW : CREATE_ALWAYS,
                             FILE_ATTRIBUTE_NORMAL | (newLog ? FILE_FLAG_OPEN_REPARSE_POINT : 0), nullptr);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    if (log == INVALID_HANDLE_VALUE || nul == INVALID_HANDLE_VALUE) {
        if (log != INVALID_HANDLE_VALUE) CloseHandle(log);
        if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
        return 3;
    }
    STARTUPINFOW si{sizeof(si)};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul;
    si.hStdOutput = log;
    si.hStdError = log;
    std::wstring cmd = commandLine;
    PROCESS_INFORMATION pi{};
    DWORD code = 4;
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, workDir.c_str(), &si, &pi)) {
        WaitForSingleObject(pi.hProcess, INFINITE);
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    } else {
        const std::string msg = "Error: could not start the command (" + std::to_string(GetLastError()) + ")\n";
        DWORD wrote = 0;
        WriteFile(log, msg.data(), static_cast<DWORD>(msg.size()), &wrote, nullptr);
    }
    CloseHandle(log);
    CloseHandle(nul);
    return code;
}

void log(const std::string& line) {
    std::fprintf(stderr, "%s\n", line.c_str());
    std::fflush(stderr);
}

std::wstring env(const wchar_t* name) {
    const DWORD n = GetEnvironmentVariableW(name, nullptr, 0);
    if (n == 0) return {};
    std::wstring v(n, L'\0');
    v.resize(GetEnvironmentVariableW(name, v.data(), n));
    return v;
}

bool pathExists(const fs::path& p) {
    std::error_code ec;
    return fs::exists(p, ec);
}

// oneAPI のルート直下の vtune フォルダーから bin64 を探す。latest がなければ一番新しい版
fs::path binUnderVtuneRoot(const fs::path& vtuneRoot) {
    std::error_code ec;
    if (pathExists(vtuneRoot / L"latest" / L"bin64" / L"vtune.exe")) return vtuneRoot / L"latest" / L"bin64";
    fs::path best;
    for (const auto& e : fs::directory_iterator(vtuneRoot, ec)) {
        if (ec) break;
        if (!e.is_directory(ec) || !pathExists(e.path() / L"bin64" / L"vtune.exe")) continue;
        if (best.empty() || e.path().filename() > best.filename()) best = e.path();
    }
    return best.empty() ? best : best / L"bin64";
}

// vtune.exe のあるフォルダーを探す。環境変数 (setvars.bat が設定するもの)、既定のインストール先、PATH の順
fs::path findVtuneBin() {
    if (const auto dir = env(L"VTUNE_PROFILER_DIR"); fs::path(dir).is_absolute() && pathExists(fs::path(dir) / L"bin64" / L"vtune.exe"))
        return fs::path(dir) / L"bin64";
    std::vector<fs::path> roots;
    if (const auto r = env(L"ONEAPI_ROOT"); fs::path(r).is_absolute()) roots.emplace_back(r);
    for (const wchar_t* var : {L"ProgramFiles(x86)", L"ProgramFiles"})
        if (const auto pf = env(var); !pf.empty()) roots.emplace_back(fs::path(pf) / L"Intel" / L"oneAPI");
    for (const auto& r : roots)
        if (const fs::path bin = binUnderVtuneRoot(r / L"vtune"); !bin.empty()) return bin;
    // SearchPathW は使わない (カレントディレクトリも探す)
    for (const auto& dir : vtune::searchDirs(env(L"PATH"), env(L"PRESTOIDE_PROJECT_ROOT")))
        if (pathExists(dir / L"vtune.exe")) return dir;
    return {};
}

// 結果の置き場所。プロジェクトのフォルダーは汚さない
fs::path resultsBase() {
    fs::path base = env(L"LOCALAPPDATA");
    if (base.empty()) base = fs::temp_directory_path();
    return base / L"wheatBread1306" / L"PrestoIDE" / L"vtune";
}

std::wstring timestamp() {
    SYSTEMTIME t{};
    GetLocalTime(&t);
    wchar_t buf[32];
    std::swprintf(buf, 32, L"%04d%02d%02d-%02d%02d%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    return buf;
}

fs::path lastFile() { return resultsBase() / L"last.txt"; }

void saveLast(const fs::path& resultDir) {
    std::error_code ec;
    fs::create_directories(resultsBase(), ec);
    std::ofstream(lastFile(), std::ios::binary | std::ios::trunc) << toUtf8(resultDir.wstring());
}

fs::path loadLast() {
    std::ifstream f(lastFile(), std::ios::binary);
    std::string s((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return s.empty() ? fs::path{} : fs::path(toWide(s));
}

// GUI に渡すのは、結果フォルダーの中の .vtune (あれば)。なければフォルダーそのもの
fs::path resultToOpen(const fs::path& dir) {
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(dir, ec)) {
        if (ec) break;
        if (e.is_regular_file(ec) && e.path().extension() == L".vtune") return e.path();
    }
    return dir;
}

void openInGui(App& app, const fs::path& resultDir) {
    if (!pathExists(resultDir)) {
        app.plugin.notify("結果が見つかりません: " + toUtf8(resultDir.wstring()), "error");
        return;
    }
    if (app.guiExe.empty() || !pathExists(app.guiExe)) {
        app.plugin.notify("vtune-gui.exe が見つかりません。結果の場所: " + toUtf8(resultDir.wstring()), "warning");
        return;
    }
    const std::wstring params = vtune::quoted(resultToOpen(resultDir).wstring());
    if (reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", app.guiExe.c_str(), params.c_str(), nullptr, SW_SHOWNORMAL)) <= 32)
        app.plugin.notify("VTune GUI を起動できませんでした", "error");
}

struct Launched {
    HANDLE process = nullptr;
    DWORD error = 0;  // 起動できなかったときの Win32 エラー
};

// 管理者権限が要る解析は、このプラグイン自身を --elevated-run で runas 起動する。昇格した側が vtune.exe を動かし、
// 出力をログに残して終わる (昇格した vtune.exe のコンソールは終了と同時に消えるので、失敗の理由が読めないため)。
// 要らない解析は cmd 経由で起動し、失敗したときにコンソールを閉じずにメッセージを読めるようにする
Launched launch(const vtune::Analysis& a, const vtune::CollectPaths& p, const std::wstring& logPath) {
    std::wstring file, params;
    if (a.elevate) {
        wchar_t self[MAX_PATH]{};
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        file = self;
        params = std::wstring(vtune::kHelperSwitch) + L" " + vtune::quoted(logPath) + L" " + vtune::quoted(p.vtuneExe) + L" " +
                 vtune::quoted(std::wstring(a.commandId.begin(), a.commandId.end())) + L" " + vtune::quoted(p.resultDir) + L" " +
                 vtune::quoted(p.workDir) + L" " + vtune::quoted(p.exe) + L" " + vtune::quoted(p.sourceDir);
    } else {
        file = env(L"ComSpec");
        if (file.empty()) file = L"cmd.exe";
        params = vtune::cmdParameters(a, p);
    }
    SHELLEXECUTEINFOW sei{sizeof(sei)};
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    sei.lpVerb = a.elevate ? L"runas" : L"open";
    sei.lpFile = file.c_str();
    sei.lpParameters = params.c_str();
    // vtune.exe は結果の置き場で動かす (ビルドのフォルダーに置かれた DLL を読まないように)。計測する exe の作業フォルダーは -app-working-dir
    const std::wstring ownDir = fs::path(p.resultDir).parent_path().wstring();
    sei.lpDirectory = ownDir.c_str();
    sei.nShow = SW_SHOWNORMAL;
    Launched out;
    if (!ShellExecuteExW(&sei) || !sei.hProcess) out.error = GetLastError();
    else out.process = sei.hProcess;
    log("vtune: " + toUtf8(file) + " " + toUtf8(params));
    return out;
}

void startCollect(App& app, const vtune::Analysis& a, const presto::Json& buildTargets) {
    const auto target = vtune::pickTarget(buildTargets);
    if (!target) {
        app.plugin.notify("計測できる exe がありません。先にビルドして、実行できる対象を選んでください", "error");
        return;
    }
    const fs::path exe = fs::path(toWide(target->artifact)).lexically_normal();
    if (!pathExists(exe)) {
        app.plugin.notify("exe がありません (先にビルドしてください): " + target->artifact, "error");
        return;
    }
    const fs::path vtuneBin = findVtuneBin();
    if (vtuneBin.empty()) {
        app.plugin.notify("Intel VTune Profiler が見つかりません。oneAPI をインストールするか、vtune.exe を PATH に通してください", "error");
        return;
    }
    app.guiExe = vtuneBin / L"vtune-gui.exe";

    const fs::path dir = resultsBase() / exe.stem() / (toWide(std::string(a.commandId)) + L"-" + timestamp());
    std::error_code ec;
    fs::create_directories(dir.parent_path(), ec);

    vtune::CollectPaths p;
    p.vtuneExe = (vtuneBin / L"vtune.exe").wstring();
    p.exe = exe.wstring();
    p.resultDir = dir.wstring();
    p.workDir = exe.parent_path().wstring();
    p.sourceDir = !env(L"PRESTOIDE_PROJECT_ROOT").empty() ? env(L"PRESTOIDE_PROJECT_ROOT") : toWide(buildTargets["root"].asString());
    for (const auto* s : {&p.vtuneExe, &p.exe, &p.resultDir, &p.workDir, &p.sourceDir}) {
        if (vtune::unsafeForCmd(*s)) {
            app.plugin.notify("パスに \" または % が含まれるため計測できません: " + toUtf8(*s), "error");
            return;
        }
    }

    const std::wstring logPath = a.elevate ? dir.wstring() + L".log" : std::wstring();
    const Launched l = launch(a, p, logPath);
    if (!l.process) {
        if (l.error == ERROR_CANCELLED) app.plugin.notify("管理者権限の確認が取り消されたため、計測しませんでした", "warning");
        else app.plugin.notify("VTune を起動できませんでした (エラー " + std::to_string(l.error) + ")", "error");
        return;
    }

    app.running = true;
    app.plugin.notify(std::string(a.label) + " の計測を始めます: " + target->name, "info");
    // 終わるまで待つのは別スレッド。終わったら UI スレッドへ知らせる
    std::thread([hwnd = app.hwnd, h = l.process, dir, label = std::string(a.label), logPath] {
        WaitForSingleObject(h, INFINITE);
        auto* done = new Finished{dir, label, 1, logPath};
        GetExitCodeProcess(h, &done->exitCode);
        CloseHandle(h);
        if (!PostMessageW(hwnd, kMsgDone, 0, reinterpret_cast<LPARAM>(done))) delete done;
    }).detach();
}

// 結果画面の各行に、その行のソースを入れる (字下げは落とす)。ファイルは 1 回だけ読む
void fillSourceText(std::vector<vtune::HotFunction>& functions, const std::wstring& root) {
    std::map<std::wstring, std::vector<std::wstring>> cache;  // ファイル → 行
    for (auto& f : functions) {
        for (auto& r : f.rows) {
            auto it = cache.find(r.file);
            if (it == cache.end()) {
                std::vector<std::wstring> lines;
                const std::wstring all = toWideAuto(vtune::safeSourcePath(r.file, root) ? readFile(r.file, kMaxSourceBytes) : std::string());
                for (size_t pos = 0; pos <= all.size();) {
                    size_t end = all.find(L'\n', pos);
                    if (end == std::wstring::npos) end = all.size();
                    lines.emplace_back(all, pos, end - pos);
                    pos = end + 1;
                }
                it = cache.emplace(r.file, std::move(lines)).first;
            }
            if (r.line < 1 || static_cast<size_t>(r.line) > it->second.size()) continue;
            std::wstring_view t = it->second[static_cast<size_t>(r.line) - 1];
            while (!t.empty() && (t.back() == L'\r' || t.back() == L' ' || t.back() == L'\t')) t.remove_suffix(1);
            while (!t.empty() && (t.front() == L' ' || t.front() == L'\t')) t.remove_prefix(1);
            r.text = std::wstring(t.substr(0, 200));
        }
    }
}

void ensureGuiExe(App& app) {
    if (const fs::path bin = findVtuneBin(); !bin.empty()) app.guiExe = bin / L"vtune-gui.exe";
}

// 結果画面を作れなかった。理由を知らせるだけで、VTune の画面は勝手には開かない
void heatFailed(App& app, const std::string& why) {
    app.plugin.notify("結果画面を作れませんでした: " + why, "warning");
}

// 結果から行別の CPU 時間を取り出し (vtune -report)、エディタの行の背景色にする。時間がかかるので別スレッドで動かす
void startHeat(App& app, const fs::path& resultDir) {
    if (app.heatBusy) {
        app.plugin.notify("結果画面を作っている最中です", "warning");
        return;
    }
    app.lastResult = resultDir;
    const fs::path bin = findVtuneBin();
    if (bin.empty()) {
        heatFailed(app, "Intel VTune Profiler が見つかりません");
        return;
    }
    const std::wstring vtuneExe = (bin / L"vtune.exe").wstring();
    const std::wstring csv = resultDir.wstring() + L".heat.csv", logFile = resultDir.wstring() + L".heat.log";
    const std::wstring summaryCsv = resultDir.wstring() + L".summary.csv";
    const std::wstring root = env(L"PRESTOIDE_PROJECT_ROOT");
    if (vtune::unsafeForCmd(vtuneExe) || vtune::unsafeForCmd(csv) || vtune::unsafeForCmd(summaryCsv) || vtune::unsafeForCmd(resultDir.wstring())) {
        heatFailed(app, "パスに \" または % が含まれます");
        return;
    }
    app.heatBusy = true;
    std::thread([hwnd = app.hwnd, vtuneExe, resultDir, csv, summaryCsv, logFile, root] {
        auto* result = new HeatResult;
        std::error_code ec;
        fs::remove(csv, ec);
        fs::remove(summaryCsv, ec);
        const std::wstring workDir = resultDir.parent_path().wstring();
        // 概要はどの解析でも取れる。関数の表 (hotspots のレポート) は、取れない解析もある (その解析では出さない)
        const DWORD summaryCode = runHidden(vtune::quoted(vtuneExe) + L" " + vtune::summaryArgs(resultDir.wstring(), summaryCsv), workDir, logFile);
        const std::string summaryLog = readFile(logFile);
        if (summaryCode == 0 && pathExists(summaryCsv)) result->summary = vtune::parseSummaryCsv(toWideAuto(readFile(summaryCsv)));
        const DWORD code = runHidden(vtune::quoted(vtuneExe) + L" " + vtune::reportArgs(resultDir.wstring(), csv), workDir, logFile);
        if (code == 0 && pathExists(csv)) {
            const std::wstring text = toWideAuto(readFile(csv));
            const auto rows = vtune::parseHotspotsCsv(text);
            result->unit = toUtf8(vtune::hotspotsEventName(text));
            result->files = vtune::buildHeat(rows, root);
            result->functions = vtune::buildFunctions(rows, root);
            result->total = vtune::totalSeconds(rows);
            result->split = vtune::splitSeconds(rows, root);
            result->root = root;
            fillSourceText(result->functions, root);
        }
        if (result->summary.empty() && result->functions.empty()) {
            const std::string why = vtune::failureReason(summaryCode != 0 ? summaryLog : readFile(logFile));
            result->error = (why.empty() ? std::string("vtune -report が失敗しました") : why) + " (終了コード " + std::to_string(summaryCode) + ")";
        }
        if (!PostMessageW(hwnd, kMsgHeat, 0, reinterpret_cast<LPARAM>(result))) delete result;
    }).detach();
}

std::string percentText(double fraction) {
    char b[32];
    std::snprintf(b, sizeof(b), "%.1f%%", fraction * 100.0);
    return b;
}

// エディタの行の色を付ける・消す
void applyColors(App& app, bool on) {
    app.colorsOn = on;
    app.plugin.clearDecorations();  // 前の結果の色を消してから付ける
    if (!on) return;
    for (const auto& f : app.lastHeat) {
        app.plugin.setDecorations(toUtf8(f.file), f.lines, [file = toUtf8(f.file)](bool ok, const presto::Json& res) {
            if (!ok) log("setDecorations failed: " + file + " " + presto::dumpJson(res));
        });
    }
}

std::wstring pageDataJson(const App& app, const HeatResult& r) {
    presto::Json functions = presto::Json::makeArray();
    for (const auto& f : r.functions) {
        presto::Json rows = presto::Json::makeArray();
        for (const auto& row : f.rows)
            rows.push(presto::Json::makeObject()
                          .set("file", toUtf8(row.file))
                          .set("line", row.line)
                          .set("seconds", row.seconds)
                          .set("fraction", row.fraction)
                          .set("text", toUtf8(row.text)));
        functions.push(presto::Json::makeObject()
                           .set("name", toUtf8(f.name))
                           .set("module", toUtf8(f.module))
                           .set("seconds", f.seconds)
                           .set("wait", f.wait)
                           .set("fraction", f.fraction)
                           .set("inProject", f.inProject)
                           .set("rows", std::move(rows)));
    }
    presto::Json summary = presto::Json::makeArray();
    for (const auto& s : r.summary) {
        presto::Json cells = presto::Json::makeArray();
        for (const auto& c : s.cells) cells.push(toUtf8(c));
        summary.push(presto::Json::makeObject().set("level", s.level).set("cells", std::move(cells)));
    }
    const std::string analysis = vtune::analysisLabelOfResult(app.lastResult.filename().wstring());
    const std::wstring program = app.lastResult.parent_path().filename().wstring();
    return toWide(presto::dumpJson(presto::Json::makeObject()
                                       .set("type", "result")
                                       .set("title", toUtf8(program.empty() ? app.lastResult.filename().wstring() : program))
                                       .set("analysis", analysis.empty() ? std::string("VTune") : analysis)
                                       .set("summary", std::move(summary))
                                       .set("total", r.total)
                                       .set("unit", r.unit)
                                       .set("project", r.split.project)
                                       .set("outside", r.split.outside)
                                       .set("unknown", r.split.unknown)
                                       .set("functions", std::move(functions))));
}

void postToPage(App& app, const std::wstring& json) {
    if (app.view.web && app.view.pageReady && !json.empty()) app.view.web->PostWebMessageAsJson(json.c_str());
}

void onPageMessage(App& app, const std::string& text) {
    presto::Json m;
    if (!presto::parseJson(text, m)) return;
    const std::string type = m["type"].asString();
    if (type == "ready") {
        app.view.pageReady = true;
        postToPage(app, app.view.pageJson);
    } else if (type == "open") {
        const std::wstring file = toWide(m["file"].asString());
        if (!app.view.files.count(vtune::slashed(file))) return;  // 一覧にないファイルは開かない
        app.plugin.callTool("openFile", presto::Json::makeObject().set("filePath", m["file"].asString()).set("line", static_cast<int>(m["line"].asInt64())));
    } else if (type == "openVtune") {
        ensureGuiExe(app);
        openInGui(app, app.lastResult);
    }
}

LRESULT CALLBACK viewProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
    } else if (app && msg == WM_SIZE && app->view.controller) {
        RECT rc{0, 0, LOWORD(lp), HIWORD(lp)};
        app->view.controller->put_Bounds(rc);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// プラグインのフォルダーの web/ (presto-vtune.exe は bin/ の中にある)
fs::path webDir() {
    wchar_t buf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return fs::path(buf).parent_path().parent_path() / L"web";
}

void setupWebView(App& app, ICoreWebView2Controller* c) {
    ResultView& v = app.view;
    v.controller = c;
    c->get_CoreWebView2(&v.web);
    if (ComPtr<ICoreWebView2Controller2> c2; SUCCEEDED(v.controller.As(&c2))) c2->put_DefaultBackgroundColor(COREWEBVIEW2_COLOR{255, 30, 31, 34});
    if (ComPtr<ICoreWebView2Settings> st; SUCCEEDED(v.web->get_Settings(&st))) {
        st->put_AreDefaultContextMenusEnabled(FALSE);
        st->put_AreDevToolsEnabled(FALSE);
        st->put_IsStatusBarEnabled(FALSE);
        st->put_IsZoomControlEnabled(FALSE);
    }
    EventRegistrationToken token{};
    v.web->add_WebMessageReceived(Callback<ICoreWebView2WebMessageReceivedEventHandler>([&app](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                                       LPWSTR s = nullptr;
                                       if (SUCCEEDED(args->TryGetWebMessageAsString(&s)) && s) {
                                           onPageMessage(app, toUtf8(s));
                                           CoTaskMemFree(s);
                                       }
                                       return S_OK;
                                   }).Get(),
                                   &token);
    // この画面の外へは移動させない。新しいウィンドウも開かせない
    v.web->add_NavigationStarting(Callback<ICoreWebView2NavigationStartingEventHandler>([](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
                                      LPWSTR uri = nullptr;
                                      if (SUCCEEDED(args->get_Uri(&uri)) && uri) {
                                          if (std::wstring_view(uri).rfind(L"https://vtune.plugin/", 0) != 0) args->put_Cancel(TRUE);
                                          CoTaskMemFree(uri);
                                      }
                                      return S_OK;
                                  }).Get(),
                                  &token);
    v.web->add_NewWindowRequested(Callback<ICoreWebView2NewWindowRequestedEventHandler>([](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
                                      args->put_Handled(TRUE);
                                      return S_OK;
                                  }).Get(),
                                  &token);
    if (ComPtr<ICoreWebView2_3> w3; SUCCEEDED(v.web.As(&w3)))
        w3->SetVirtualHostNameToFolderMapping(L"vtune.plugin", webDir().c_str(), COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_DENY_CORS);
    RECT rc{};
    GetClientRect(v.wnd, &rc);
    c->put_Bounds(rc);
    c->put_IsVisible(TRUE);
    v.web->Navigate(L"https://vtune.plugin/index.html");
}

void ensureView(App& app) {
    ResultView& v = app.view;
    if (!v.wnd) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = viewProc;
        wc.hInstance = app.inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"PrestoVtuneResult";
        RegisterClassExW(&wc);
        v.wnd = CreateWindowExW(0, wc.lpszClassName, L"VTune", WS_POPUP, 0, 0, 900, 600, nullptr, nullptr, app.inst, &app);
        if (!pathExists(webDir() / L"index.html")) {
            app.plugin.notify("結果画面のファイルが見つかりません: " + toUtf8((webDir() / L"index.html").wstring()), "error");
        } else {
            // WebView2 のデータの置き場。同じ場所を使う別の WebView2 (別の PrestoIDE のプラグインなど) があると、そちらのブラウザーに相乗りする
            // (起動時の指定が効かない)。テストが自分専用の場所を使えるよう、環境変数で変えられる
            const std::wstring dataDir = env(L"PRESTOIDE_VTUNE_WEBVIEW_DATA").empty() ? (resultsBase() / L"webview").wstring() : env(L"PRESTOIDE_VTUNE_WEBVIEW_DATA");
            auto envDone = Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>([&app](HRESULT hr, ICoreWebView2Environment* env) -> HRESULT {
                if (FAILED(hr) || !env) {
                    app.plugin.notify("WebView2 を初期化できません (WebView2 Runtime が入っているか確かめてください)", "error");
                    return S_OK;
                }
                env->CreateCoreWebView2Controller(app.view.wnd, Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>([&app](HRESULT hr2, ICoreWebView2Controller* c) -> HRESULT {
                                                      if (FAILED(hr2) || !c) {
                                                          app.plugin.notify("結果画面の表示領域を作れません", "error");
                                                          return S_OK;
                                                      }
                                                      setupWebView(app, c);
                                                      return S_OK;
                                                  }).Get());
                return S_OK;
            });
            if (FAILED(CreateCoreWebView2EnvironmentWithOptions(nullptr, dataDir.c_str(), nullptr, envDone.Get())))
                app.plugin.notify("WebView2 を初期化できません (WebView2 Runtime が入っているか確かめてください)", "error");
        }
    }
    if (!v.attached) {
        v.attached = true;
        app.plugin.attachWindow(v.wnd, "VTune: 結果");
    }
}

void showResult(App& app, const HeatResult& r) {
    ResultView& v = app.view;
    v.files.clear();
    for (const auto& f : r.functions)
        for (const auto& row : f.rows)
            if (vtune::safeSourcePath(row.file, r.root)) v.files.insert(vtune::slashed(row.file));
    v.pageJson = pageDataJson(app, r);
    ensureView(app);
    postToPage(app, v.pageJson);  // 画面がすでに開いていれば、入れ替える。まだなら ready のあとで送る
}

void onHeat(App& app, const HeatResult& r) {
    app.heatBusy = false;
    if (!r.error.empty()) {
        heatFailed(app, r.error);
        return;
    }
    app.lastHeat = r.files;
    applyColors(app, !r.files.empty());
    showResult(app, r);
    if (r.functions.empty()) {
        app.plugin.notify("結果を、タブ「VTune: 結果」に出しました", "info");
        return;
    }
    const auto& top = r.functions.front();
    app.plugin.notify(toUtf8(top.name) + (top.module.empty() ? "" : " (" + toUtf8(top.module) + ")") + " が全体の " + percentText(top.fraction) +
                          " を使っています。" + std::to_string(r.functions.size()) + " 個の関数を、タブ「VTune: 結果」に出しました",
                      "info");
}

void onFinished(App& app, const Finished& f) {
    app.running = false;
    if (f.exitCode != 0 || !pathExists(f.resultDir)) {
        std::string reason;
        if (!f.logPath.empty()) {
            reason = vtune::failureReason(readFile(f.logPath));
        }
        app.plugin.notify(f.label + " の計測に失敗しました" + (reason.empty() ? "" : ": " + reason) + " (終了コード " +
                              std::to_string(f.exitCode) + ")",
                          "error");
        return;
    }
    saveLast(f.resultDir);
    // 自前の結果画面を出す (VTune の画面は勝手には開かない)
    app.plugin.notify(f.label + " の計測が終わりました。結果画面を作っています", "info");
    startHeat(app, f.resultDir);
}

void onCommand(App& app, const std::string& id) {
    if (id == "heat-clear") {
        applyColors(app, false);
        app.plugin.notify("行の色を消しました", "info");
        return;
    }
    if (id == "heat-last") {
        const fs::path last = loadLast();
        if (last.empty()) {
            app.plugin.notify("表示できる結果がまだありません", "warning");
            return;
        }
        startHeat(app, last);
        return;
    }
    if (id == "open-last") {
        const fs::path last = loadLast();
        if (last.empty()) {
            app.plugin.notify("開く結果がまだありません", "warning");
            return;
        }
        if (const fs::path bin = findVtuneBin(); !bin.empty()) app.guiExe = bin / L"vtune-gui.exe";
        openInGui(app, last);
        return;
    }
    const vtune::Analysis* a = vtune::findAnalysis(id);
    if (!a) return;
    if (app.running) {
        app.plugin.notify("計測中です。終わってからもう一度実行してください", "warning");
        return;
    }
    app.plugin.callTool("presto_buildTargets", presto::Json::makeObject(), [&app, a](bool ok, const presto::Json& res) {
        presto::Json targets;
        const auto& content = res["content"];
        if (!ok || !content.isArray() || content.array.empty() || !presto::parseJson(content.array[0]["text"].asString(), targets)) {
            app.plugin.notify("プロジェクトの対象を取得できませんでした", "error");
            return;
        }
        startCollect(app, *a, targets);
    });
}

LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
    } else if (app && msg == kMsgRpc) {
        app->plugin.poll();
        return 0;
    } else if (app && msg == kMsgDone) {
        std::unique_ptr<Finished> f(reinterpret_cast<Finished*>(lp));
        onFinished(*app, *f);
        return 0;
    } else if (app && msg == kMsgHeat) {
        std::unique_ptr<HeatResult> r(reinterpret_cast<HeatResult*>(lp));
        onHeat(*app, *r);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// 昇格して呼ばれたときの動き: --elevated-run <ログ> <vtune.exe> <解析> <結果> <作業フォルダー> <exe> <ソース>。
// vtune.exe を (画面なしで) 動かし、出力をログに書いて、vtune の終了コードで終わる。
// 受け付けるのは vtune.exe と表にある解析だけ。ログと結果は、結果の置き場所の形をしたパスだけ (昇格した書き込みの行き先を絞る)
int runElevated(int argc, wchar_t** argv) {
    if (argc != 9) return 2;
    const fs::path logPath = argv[2], vtuneExe = argv[3], resultDir = argv[5];
    const vtune::Analysis* a = vtune::findAnalysis(toUtf8(argv[4]));
    if (!a || !vtune::isVtuneExe(vtuneExe) || !pathExists(vtuneExe) || !logPath.is_absolute() || logPath.extension() != L".log" ||
        !resultDir.is_absolute() || !vtune::looksLikeResultsPath(logPath) || !vtune::looksLikeResultsPath(resultDir))
        return 2;
    const vtune::CollectPaths p{vtuneExe.wstring(), argv[7], resultDir.wstring(), argv[6], argv[8]};
    for (const auto* s : {&p.exe, &p.workDir, &p.sourceDir})
        if (vtune::unsafeForCmd(*s)) return 2;

    return static_cast<int>(runHidden(vtune::quoted(p.vtuneExe) + L" " + vtune::collectArgs(*a, p), resultDir.parent_path().wstring(), logPath, true));
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    int argc = 0;
    if (wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc); argv && argc > 1 && vtune::kHelperSwitch == argv[1]) {
        const int code = runElevated(argc, argv);
        LocalFree(argv);
        return code;
    }
    // 本体は DPI に対応している。こちらが対応していないと、埋め込んだ WebView2 の大きさがタブとずれる (拡大率 150% だと縮む)
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    App app;
    app.inst = inst;
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = wndProc;
    wc.hInstance = inst;
    wc.lpszClassName = L"PrestoVtunePlugin";
    RegisterClassExW(&wc);
    app.hwnd = CreateWindowExW(0, wc.lpszClassName, L"VTune", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, inst, &app);
    if (!app.hwnd) return 1;

    app.plugin.onCommand([&app](const std::string& id) { onCommand(app, id); });
    app.plugin.onShutdown([&app] {
        if (app.view.controller) app.view.controller->Close();
        PostQuitMessage(0);
    });
    app.plugin.start(app.hwnd, kMsgRpc, "presto-vtune", "0.1.0");

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
