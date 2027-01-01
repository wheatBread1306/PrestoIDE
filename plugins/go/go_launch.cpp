// go プラグインが同梱する Go の起動役。探す順は PATH の go.exe、環境変数 GOROOT、%ProgramFiles%\Go、%LOCALAPPDATA%\Programs\Go
#include <filesystem>

#include "launcher/launcher.h"

namespace {

namespace fs = std::filesystem;

std::wstring inRoot(const fs::path& root) {
    if (root.empty()) return {};
    std::error_code ec;
    const fs::path p = root / L"bin" / L"go.exe";
    return fs::is_regular_file(p, ec) ? p.wstring() : std::wstring{};
}

std::wstring findGo() {
    if (auto p = launcher::findOnPath(L"go.exe"); !p.empty()) return p;
    if (auto p = inRoot(launcher::envVar(L"GOROOT")); !p.empty()) return p;
    if (auto p = inRoot(fs::path(launcher::envVar(L"ProgramFiles")) / L"Go"); !p.empty()) return p;
    if (auto p = inRoot(fs::path(launcher::envVar(L"LOCALAPPDATA")) / L"Programs" / L"Go"); !p.empty()) return p;
    return {};
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    static const launcher::Runtime rt{findGo, "Go が見つかりません。https://go.dev/dl/ から Go を入れてください"};
    return launcher::run(rt, argc, argv);
}
