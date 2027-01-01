// csharp プラグインが同梱する .NET の起動役。探す順は PATH の dotnet.exe、環境変数 DOTNET_ROOT、%ProgramFiles%\dotnet
#include <windows.h>

#include <filesystem>

#include "launcher/launcher.h"

namespace {

namespace fs = std::filesystem;

std::wstring inDir(const std::wstring& dir) {
    if (dir.empty()) return {};
    std::error_code ec;
    const fs::path p = fs::path(dir) / L"dotnet.exe";
    return fs::is_regular_file(p, ec) ? p.wstring() : std::wstring{};
}

std::wstring findDotnet() {
    if (auto p = launcher::findOnPath(L"dotnet.exe"); !p.empty()) return p;
    if (auto p = inDir(launcher::envVar(L"DOTNET_ROOT")); !p.empty()) return p;
    if (auto p = inDir(fs::path(launcher::envVar(L"ProgramFiles")) / L"dotnet"); !p.empty()) return p;
    return {};
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    // 本体はプラグインを隠しコンソール付きで起動する。そのコードページが OEM (日本語の Windows なら 932) のままだと、
    // .NET の Console が Shift-JIS で書き出す。子はこのコンソールを引き継ぐので、UTF-8 にしておく
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    static const launcher::Runtime rt{findDotnet, ".NET が見つかりません。https://dotnet.microsoft.com/download から .NET SDK を入れてください"};
    return launcher::run(rt, argc, argv);
}
