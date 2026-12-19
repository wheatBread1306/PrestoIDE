// VTune プラグイン: ビルドした exe を Intel VTune Profiler で計測し、結果を VTune GUI で開く。
// Hotspots は、行別の CPU 時間をエディタの行の背景色 (熱量) にも出す。
// 画面は持たない (メッセージ専用のウィンドウだけ)。PrestoIDE 本体は通常権限のまま動く。
// 管理者権限が要る解析は、このプラグイン自身を --elevated-run で runas 起動し、昇格した側が vtune.exe を動かす (UAC の確認が出る)。
// 昇格するのはその実行だけで、PrestoIDE とこのプラグイン本体は通常権限のまま。
#include <windows.h>
#include <shellapi.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "presto_plugin.h"
#include "vtune_logic.h"

namespace fs = std::filesystem;

namespace {

constexpr UINT kMsgRpc = WM_APP + 1;
constexpr UINT kMsgDone = WM_APP + 2;
constexpr UINT kMsgHeat = WM_APP + 3;

struct Finished {
    fs::path resultDir;
    std::string label;
    DWORD exitCode = 0;
    fs::path logPath;  // 昇格して動かしたときの VTune の出力。失敗の理由を取り出す
    bool heat = false;  // 終わったら行の色も出す
};

struct HeatResult {  // 行の色を作る仕事の結果 (別スレッドから UI スレッドへ渡す)
    std::vector<vtune::FileHeat> files;
    std::string error;  // 空でなければ失敗
};

struct App {
    HWND hwnd = nullptr;
    presto::Plugin plugin;
    bool running = false;  // 計測中。同時には 1 つだけ
    bool heatBusy = false;  // 行の色を作っている最中
    fs::path guiExe;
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

std::string readFile(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// コマンドを画面なしで動かし、出力 (標準出力と標準エラー) をログに書いて、終了コードを返す。
// ログを作れなければ 3、起動できなければ 4 (理由をログに書く)
DWORD runHidden(const std::wstring& commandLine, const std::wstring& workDir, const fs::path& logPath) {
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE log = CreateFileW(logPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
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
    if (const auto dir = env(L"VTUNE_PROFILER_DIR"); !dir.empty() && pathExists(fs::path(dir) / L"bin64" / L"vtune.exe"))
        return fs::path(dir) / L"bin64";
    std::vector<fs::path> roots;
    if (const auto r = env(L"ONEAPI_ROOT"); !r.empty()) roots.emplace_back(r);
    for (const wchar_t* var : {L"ProgramFiles(x86)", L"ProgramFiles"})
        if (const auto pf = env(var); !pf.empty()) roots.emplace_back(fs::path(pf) / L"Intel" / L"oneAPI");
    for (const auto& r : roots)
        if (const fs::path bin = binUnderVtuneRoot(r / L"vtune"); !bin.empty()) return bin;
    wchar_t found[MAX_PATH]{};
    if (SearchPathW(nullptr, L"vtune.exe", nullptr, MAX_PATH, found, nullptr) > 0) return fs::path(found).parent_path();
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
    sei.lpDirectory = p.workDir.c_str();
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
    std::thread([hwnd = app.hwnd, h = l.process, dir, label = std::string(a.label), logPath, heat = a.heat] {
        WaitForSingleObject(h, INFINITE);
        auto* done = new Finished{dir, label, 1, logPath, heat};
        GetExitCodeProcess(h, &done->exitCode);
        CloseHandle(h);
        if (!PostMessageW(hwnd, kMsgDone, 0, reinterpret_cast<LPARAM>(done))) delete done;
    }).detach();
}

// 結果から行別の CPU 時間を取り出し (vtune -report)、エディタの行の背景色にする。時間がかかるので別スレッドで動かす
void startHeat(App& app, const fs::path& resultDir) {
    if (app.heatBusy) {
        app.plugin.notify("行の色を作っている最中です", "warning");
        return;
    }
    const fs::path bin = findVtuneBin();
    if (bin.empty()) {
        app.plugin.notify("Intel VTune Profiler が見つかりません", "error");
        return;
    }
    const std::wstring vtuneExe = (bin / L"vtune.exe").wstring();
    const std::wstring csv = resultDir.wstring() + L".heat.csv", logFile = resultDir.wstring() + L".heat.log";
    const std::wstring root = env(L"PRESTOIDE_PROJECT_ROOT");
    if (vtune::unsafeForCmd(vtuneExe) || vtune::unsafeForCmd(csv) || vtune::unsafeForCmd(resultDir.wstring())) {
        app.plugin.notify("パスに \" または % が含まれるため、行の色を作れません", "error");
        return;
    }
    app.heatBusy = true;
    std::thread([hwnd = app.hwnd, vtuneExe, resultDir, csv, logFile, root] {
        auto* result = new HeatResult;
        std::error_code ec;
        fs::remove(csv, ec);
        const DWORD code = runHidden(vtune::quoted(vtuneExe) + L" " + vtune::reportArgs(resultDir.wstring(), csv), resultDir.parent_path().wstring(), logFile);
        if (code != 0 || !pathExists(csv)) {
            const std::string why = vtune::failureReason(readFile(logFile));
            result->error = (why.empty() ? std::string("vtune -report が失敗しました") : why) + " (終了コード " + std::to_string(code) + ")";
        } else {
            result->files = vtune::buildHeat(vtune::parseHotspotsCsv(toWideAuto(readFile(csv))), root);
        }
        if (!PostMessageW(hwnd, kMsgHeat, 0, reinterpret_cast<LPARAM>(result))) delete result;
    }).detach();
}

void onHeat(App& app, const HeatResult& r) {
    app.heatBusy = false;
    if (!r.error.empty()) {
        app.plugin.notify("行の色を作れませんでした: " + r.error, "warning");
        return;
    }
    app.plugin.clearDecorations();  // 前の結果の色を消してから付ける
    size_t lines = 0;
    for (const auto& f : r.files) {
        lines += f.lines.size();
        app.plugin.setDecorations(toUtf8(f.file), f.lines, [file = toUtf8(f.file)](bool ok, const presto::Json& res) {
            if (!ok) log("setDecorations failed: " + file + " " + presto::dumpJson(res));
        });
    }
    if (lines == 0) app.plugin.notify("色を付ける行がありませんでした (プロジェクトの外のファイルだけか、計測が短すぎます)", "info");
    else app.plugin.notify(std::to_string(lines) + " 行に熱量の色を付けました (" + std::to_string(r.files.size()) + " ファイル)", "info");
}

void onFinished(App& app, const Finished& f) {
    app.running = false;
    if (f.exitCode != 0 || !pathExists(f.resultDir)) {
        std::string reason;
        if (!f.logPath.empty()) {
            std::ifstream in(f.logPath, std::ios::binary);
            reason = vtune::failureReason(std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>()));
        }
        app.plugin.notify(f.label + " の計測に失敗しました" + (reason.empty() ? "" : ": " + reason) + " (終了コード " +
                              std::to_string(f.exitCode) + ")",
                          "error");
        return;
    }
    saveLast(f.resultDir);
    app.plugin.notify(f.label + " の計測が終わりました。VTune で結果を開きます", "info");
    openInGui(app, f.resultDir);
    if (f.heat) startHeat(app, f.resultDir);
}

void onCommand(App& app, const std::string& id) {
    if (id == "heat-clear") {
        app.plugin.clearDecorations();
        app.plugin.notify("行の色を消しました", "info");
        return;
    }
    if (id == "heat-last") {
        const fs::path last = loadLast();
        if (last.empty()) {
            app.plugin.notify("色にできる結果がまだありません", "warning");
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

    return static_cast<int>(runHidden(vtune::quoted(p.vtuneExe) + L" " + vtune::collectArgs(*a, p), p.workDir, logPath));
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    int argc = 0;
    if (wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc); argv && argc > 1 && vtune::kHelperSwitch == argv[1]) {
        const int code = runElevated(argc, argv);
        LocalFree(argv);
        return code;
    }
    App app;
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = wndProc;
    wc.hInstance = inst;
    wc.lpszClassName = L"PrestoVtunePlugin";
    RegisterClassExW(&wc);
    app.hwnd = CreateWindowExW(0, wc.lpszClassName, L"VTune", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, inst, &app);
    if (!app.hwnd) return 1;

    app.plugin.onCommand([&app](const std::string& id) { onCommand(app, id); });
    app.plugin.onShutdown([] { PostQuitMessage(0); });
    app.plugin.start(app.hwnd, kMsgRpc, "presto-vtune", "0.1.0");

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
