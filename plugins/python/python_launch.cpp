// python プラグインが同梱する Python の起動役。探す順は次のとおり。
//   1. 開いたフォルダーの .venv\Scripts\python.exe
//   2. uv python find（uv.exe が PATH にあるときだけ）
//   3. py.exe -3（Python Launcher）
//   4. PATH の python.exe（Microsoft Store の WindowsApps のものは除く。中身は入れ方の案内だけで、動かない）
// 開いたフォルダーは、先頭の引数 --folder <パス> で受ける（言語サーバーとデバッガーは、本体が現在の場所を
// プロジェクトにしないので）。なければ現在の場所。plugin.json の command に --folder {folder} を書く。
#include <windows.h>

#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "launcher/launcher.h"

namespace {

namespace fs = std::filesystem;

std::wstring g_folder;

std::wstring lower(std::wstring s) {
    std::ranges::transform(s, s.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return s;
}

bool isFile(const fs::path& p) {
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}

// 子を隠したウィンドウで起動して、標準出力を最後まで読む。10 秒で打ち切る。失敗か終了コードが 0 でなければ nullopt
std::optional<std::string> capture(const std::wstring& exe, const std::wstring& args, const std::wstring& cwd) {
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return std::nullopt;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul;
    si.hStdOutput = wr;
    si.hStdError = nul;
    PROCESS_INFORMATION pi{};
    std::wstring cmd = L"\"" + exe + L"\" " + args;
    const BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                                   cwd.empty() ? nullptr : cwd.c_str(), &si, &pi);
    CloseHandle(wr);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!ok) {
        CloseHandle(rd);
        return std::nullopt;
    }
    CloseHandle(pi.hThread);

    std::string out;
    const ULONGLONG deadline = GetTickCount64() + 10000;
    bool timedOut = false;
    for (;;) {
        DWORD avail = 0;
        if (!PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr)) break;  // 書き手が全部閉じた
        if (avail > 0) {
            char buf[4096];
            DWORD got = 0;
            if (!ReadFile(rd, buf, static_cast<DWORD>(std::min<size_t>(avail, sizeof(buf))), &got, nullptr) || got == 0) break;
            out.append(buf, got);
        } else if (GetTickCount64() > deadline) {
            timedOut = true;
            break;
        } else {
            Sleep(10);
        }
    }
    CloseHandle(rd);
    if (timedOut) TerminateProcess(pi.hProcess, 1);
    WaitForSingleObject(pi.hProcess, 2000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    if (timedOut || code != 0) return std::nullopt;
    return out;
}

// 出力の最初の行（UTF-8 か、Windows の既定の文字コード）を絶対パスの wstring にして、ファイルがあれば返す
std::wstring pathFromFirstLine(const std::string& out) {
    std::string line = out.substr(0, out.find_first_of("\r\n"));
    while (!line.empty() && (line.back() == ' ' || line.back() == '\t')) line.pop_back();
    if (line.empty()) return {};
    for (const UINT cp : {static_cast<UINT>(CP_UTF8), static_cast<UINT>(CP_ACP)}) {
        const int n = MultiByteToWideChar(cp, MB_ERR_INVALID_CHARS, line.data(), static_cast<int>(line.size()), nullptr, 0);
        if (n <= 0) continue;
        std::wstring w(static_cast<size_t>(n), L'\0');
        MultiByteToWideChar(cp, MB_ERR_INVALID_CHARS, line.data(), static_cast<int>(line.size()), w.data(), n);
        return isFile(w) ? w : std::wstring{};
    }
    return {};
}

bool isStoreStub(const std::wstring& path) {
    return lower(path).find(L"\\microsoft\\windowsapps\\") != std::wstring::npos;
}

// PATH を 1 つずつ見て、python.exe のうち Store のものでない最初のもの
std::wstring findPythonOnPath() {
    const std::wstring path = launcher::envVar(L"PATH");
    size_t pos = 0;
    while (pos <= path.size()) {
        size_t end = path.find(L';', pos);
        if (end == std::wstring::npos) end = path.size();
        std::wstring dir = path.substr(pos, end - pos);
        pos = end + 1;
        if (dir.size() >= 2 && dir.front() == L'"' && dir.back() == L'"') dir = dir.substr(1, dir.size() - 2);
        if (dir.empty()) continue;
        const fs::path candidate = fs::path(dir) / L"python.exe";
        if (isFile(candidate) && !isStoreStub(candidate.wstring())) return candidate.wstring();
    }
    return {};
}

std::wstring findPythonRaw() {
    const std::wstring folder = g_folder.empty() ? fs::current_path().wstring() : g_folder;

    if (const fs::path venv = fs::path(folder) / L".venv" / L"Scripts" / L"python.exe"; isFile(venv)) return venv.wstring();

    if (const std::wstring uv = launcher::findOnPath(L"uv.exe"); !uv.empty()) {
        if (const auto out = capture(uv, L"python find", folder)) {
            if (const std::wstring p = pathFromFirstLine(*out); !p.empty() && !isStoreStub(p)) return p;
        }
    }

    if (const std::wstring py = launcher::findOnPath(L"py.exe"); !py.empty()) {
        if (const auto out = capture(py, L"-3 -c \"import sys;print(sys.executable)\"", folder)) {
            if (const std::wstring p = pathFromFirstLine(*out); !p.empty() && !isStoreStub(p)) return p;
        }
    }

    return findPythonOnPath();
}

// .venv の Python なら VIRTUAL_ENV も合わせる（ty などが、その環境のパッケージを見つけられる）
std::wstring findPython() {
    const std::wstring exe = findPythonRaw();
    if (exe.empty()) return exe;
    const fs::path scripts = fs::path(exe).parent_path();
    if (lower(scripts.filename().wstring()) == L"scripts" && isFile(scripts.parent_path() / L"pyvenv.cfg")) {
        SetEnvironmentVariableW(L"VIRTUAL_ENV", scripts.parent_path().c_str());
    }
    return exe;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    static const launcher::Runtime rt{
        findPython,
        "Python が見つかりません。次のどれかで入れてください。\n"
        "  - https://www.python.org/downloads/ から Python 3 を入れる（py ランチャーを一緒に入れる）\n"
        "  - uv を使っているなら、uv python install\n"
        "  - 開いているフォルダーに仮想環境 .venv を作る（python -m venv .venv）\n"
        "Microsoft Store の python.exe は、Python 本体ではないので使いません。",
        true};

    // 先頭の --folder <パス> を取り除く
    std::vector<wchar_t*> rest;
    rest.push_back(argv[0]);
    int i = 1;
    if (i + 1 < argc && std::wstring(argv[i]) == L"--folder") {
        g_folder = argv[i + 1];
        i += 2;
    }
    for (; i < argc; ++i) rest.push_back(argv[i]);
    return launcher::run(rt, static_cast<int>(rest.size()), rest.data());
}
