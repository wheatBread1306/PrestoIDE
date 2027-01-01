#include "launcher.h"

#include <windows.h>

#include <string>
#include <vector>

#include "batch.h"

namespace launcher {

namespace {

void writeErr(const std::string& utf8) {
    const HANDLE h = GetStdHandle(STD_ERROR_HANDLE);
    if (!h || h == INVALID_HANDLE_VALUE) return;
    const std::string line = utf8 + "\r\n";
    DWORD written = 0;
    WriteFile(h, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
}

std::string toUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

// CommandLineToArgvW で元の 1 引数に戻る形にする
void appendQuoted(std::wstring& cmd, const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        cmd += arg;
        return;
    }
    cmd.push_back(L'"');
    size_t backslashes = 0;
    for (const wchar_t ch : arg) {
        if (ch == L'\\') {
            ++backslashes;
            continue;
        }
        if (ch == L'"') {
            cmd.append(backslashes * 2 + 1, L'\\');
            cmd.push_back(L'"');
        } else {
            cmd.append(backslashes, L'\\');
            cmd.push_back(ch);
        }
        backslashes = 0;
    }
    cmd.append(backslashes * 2, L'\\');
    cmd.push_back(L'"');
}

std::wstring searchPath(const wchar_t* pathList, const wchar_t* name, const wchar_t* ext) {
    wchar_t buf[MAX_PATH * 4];
    const DWORD n = SearchPathW(pathList, name, ext, static_cast<DWORD>(std::size(buf)), buf, nullptr);
    return n > 0 && n < std::size(buf) ? std::wstring(buf, n) : std::wstring{};
}

// 子を起動して終わりを待つ。標準入出力は自分のものをそのまま渡す
int runChild(const std::wstring& exe, const std::vector<std::wstring>& args) {
    std::wstring cmd;
    appendQuoted(cmd, exe);
    for (const auto& a : args) {
        cmd.push_back(L' ');
        appendQuoted(cmd, a);
    }

    const size_t dot = exe.find_last_of(L'.');
    const wchar_t* ext = dot == std::wstring::npos ? L"" : exe.c_str() + dot;
    if (_wcsicmp(ext, L".bat") == 0 || _wcsicmp(ext, L".cmd") == 0) {
        cmd = batchCommandLine(exe, args);
        // cmd を挟むと、無いことに CreateProcess が気付かない
        if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
            writeErr("起動できません: " + toUtf8(exe) + " (エラー " + std::to_string(ERROR_FILE_NOT_FOUND) + ")");
            return 1;
        }
        if (cmd.empty()) {
            writeErr("起動できません: バッチファイルの引数に改行は使えません");
            return 1;
        }
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi{};
    // CREATE_BREAKAWAY_FROM_JOB は付けない: 本体の Job に入ったままにする
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) {
        writeErr("起動できません: " + toUtf8(exe) + " (エラー " + std::to_string(GetLastError()) + ")");
        return 1;
    }
    CloseHandle(pi.hThread);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    return static_cast<int>(code);
}

}  // namespace

std::wstring envVar(const wchar_t* name) {
    const DWORD n = GetEnvironmentVariableW(name, nullptr, 0);
    if (n == 0) return {};
    std::wstring v(n, L'\0');
    const DWORD got = GetEnvironmentVariableW(name, v.data(), n);
    v.resize(got);
    return v;
}

std::wstring findOnPath(const wchar_t* name) {
    const std::wstring path = envVar(L"PATH");
    if (path.empty()) return {};
    return searchPath(path.c_str(), name, nullptr);
}

int run(const Runtime& rt, int argc, wchar_t** argv) {
    const std::wstring exe = rt.find();
    if (exe.empty()) {
        writeErr(rt.missing);
        return 9009;
    }

    // 実行環境が PATH になければ（emsdk の node など）、PATH の最後に足す。npm.cmd のように中で node を呼ぶ道具が動く
    const size_t slash = exe.find_last_of(L"\\/");
    const std::wstring dir = slash == std::wstring::npos ? std::wstring{} : exe.substr(0, slash);
    const std::wstring name = slash == std::wstring::npos ? exe : exe.substr(slash + 1);
    if (!dir.empty() && rt.prependPath) {
        std::wstring path = envVar(L"PATH");
        SetEnvironmentVariableW(L"PATH", (dir + (path.empty() ? L"" : L";") + path).c_str());
    } else if (!dir.empty() && findOnPath(name.c_str()).empty()) {
        std::wstring path = envVar(L"PATH");
        if (!path.empty() && path.back() != L';') path.push_back(L';');
        path += dir;
        SetEnvironmentVariableW(L"PATH", path.c_str());
    }

    std::vector<std::wstring> args;
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);

    if (!args.empty() && args[0] == L"--run") {
        if (args.size() < 2) {
            writeErr("使い方: --run <プログラム> <引数...>");
            return 2;
        }
        const std::wstring prog = args[1];
        args.erase(args.begin(), args.begin() + 2);
        std::wstring resolved;
        if (prog.find_first_of(L"\\/") != std::wstring::npos) {
            resolved = prog;
        } else if (prog.find(L'.') != std::wstring::npos) {
            resolved = findOnPath(prog.c_str());
        } else {
            for (const wchar_t* ext : {L".exe", L".cmd", L".bat"}) {
                resolved = findOnPath((prog + ext).c_str());
                if (!resolved.empty()) break;
            }
        }
        if (resolved.empty()) {
            writeErr(toUtf8(prog) + " が見つかりません");
            return 9009;
        }
        return runChild(resolved, args);
    }
    return runChild(exe, args);
}

}  // namespace launcher
