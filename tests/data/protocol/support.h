// 実物の clangd / デバッガを使うテストの共通部品。MSVC を探して環境を作り、検証用のソースをビルドする
#pragma once
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "core/files.h"
#include "core/process.h"
#include "core/text.h"

namespace support {

namespace fs = std::filesystem;
using namespace std::chrono_literals;

inline fs::path dataFile(const char* relative) { return core::pathFromUtf8(TEST_DATA_DIR) / "protocol" / relative; }

// 日本語と空白を含む作業場所。テストの exe の隣に作る (毎回作り直す)
inline fs::path workDir(const wchar_t* name) {
    const fs::path dir = core::exeDir() / L"protocol 作業" / name;
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    return dir;
}

inline std::string readText(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) throw std::runtime_error("読めません: " + core::pathUtf8(p));
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

inline void writeText(const fs::path& p, const std::string& text) {
    std::ofstream(p, std::ios::binary) << text;
}

// vcvars64.bat を通した環境。1 回だけ作る
inline const core::Environment& vcEnvironment() {
    static const core::Environment env = [] {
        core::Environment e = core::currentEnvironment();
        const fs::path installer = fs::path(e[L"ProgramFiles(x86)"]) / "Microsoft Visual Studio/Installer";
        core::ProcessOptions where;
        where.exe = installer / "vswhere.exe";
        where.args = {L"-latest", L"-products", L"*", L"-requires", L"Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                      L"-property", L"installationPath", L"-utf8"};
        const core::RunResult found = core::run(where);
        std::string root = found.out.substr(0, found.out.find_first_of("\r\n"));
        if (root.empty()) throw std::runtime_error("MSVC が見つかりません: " + found.err);
        core::prependPath(e, installer);  // vcvars が PATH から vswhere を探す
        core::ProcessOptions set;
        set.exe = fs::path(e[L"SystemRoot"]) / "System32/cmd.exe";
        // /u なら set の出力が UTF-16 になり、日本語のパスが化けない
        set.rawArgs = L"/u /d /s /c \"\"" +
                      (core::pathFromUtf8(root) / "VC/Auxiliary/Build/vcvars64.bat").wstring() + L"\" >nul && set\"";
        set.env = &e;
        const core::RunResult r = core::run(set, 60000);
        std::wstring all(r.out.size() / 2, L'\0');
        memcpy(all.data(), r.out.data(), all.size() * 2);
        core::Environment result;
        for (size_t at = 0; at < all.size();) {
            size_t end = all.find(L'\n', at);
            if (end == std::wstring::npos) end = all.size();
            std::wstring line = all.substr(at, end - at);
            if (!line.empty() && line.back() == L'\r') line.pop_back();
            if (const size_t eq = line.find(L'=', 1); eq != std::wstring::npos) result[line.substr(0, eq)] = line.substr(eq + 1);
            at = end + 1;
        }
        if (result.find(L"INCLUDE") == result.end()) throw std::runtime_error("vcvars64.bat が失敗しました: " + r.err);
        result[L"VSLANG"] = L"1033";
        return result;
    }();
    return env;
}

inline fs::path clExe() {
    const fs::path cl = core::findOnPath(vcEnvironment(), L"cl.exe");
    if (cl.empty()) throw std::runtime_error("cl.exe が見つかりません");
    return cl;
}

// source を Debug 用にビルドして exe のパスを返す。incremental なら /INCREMENTAL (CMake の Debug と同じ。呼び出しが jmp を経由する)
inline fs::path buildDebuggee(const fs::path& source, const fs::path& dir, bool incremental) {
    const fs::path exe = dir / L"検証 用.exe";
    core::ProcessOptions o;
    o.exe = clExe();
    o.args = {L"/nologo", L"/utf-8", L"/std:c++20", L"/EHsc", L"/Zi", L"/Od", L"/MDd", L"/Fe" + exe.wstring(),
              L"/Fo" + (dir / "debuggee.obj").wstring(), L"/Fd" + (dir / "compile.pdb").wstring(), source.wstring(),
              L"/link", L"/DEBUG", incremental ? L"/INCREMENTAL" : L"/INCREMENTAL:NO"};
    o.cwd = dir;
    o.env = &vcEnvironment();
    o.mergeStderr = true;
    const core::RunResult r = core::run(o, 120000);
    if (!r.started || r.exitCode != 0) throw std::runtime_error("ビルドに失敗: " + core::ensureUtf8(r.out) + r.err);
    return exe;
}

// "// @名前" がある行 (1 始まり)
inline int markedLine(const fs::path& source, const std::string& tag) {
    std::istringstream in(readText(source));
    std::string line;
    for (int n = 1; std::getline(in, line); ++n)
        if (line.find("// @" + tag) != std::string::npos) return n;
    throw std::runtime_error("目印がありません: " + tag);
}

}  // namespace support
