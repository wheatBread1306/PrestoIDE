// zig プラグインが同梱する Zig の起動役。探す順は PATH の zig.exe、%ProgramFiles%\Zig、%LOCALAPPDATA%\Programs\Zig
#include <filesystem>

#include "launcher/launcher.h"

namespace {

namespace fs = std::filesystem;

std::wstring findZig() {
    if (auto p = launcher::findOnPath(L"zig.exe"); !p.empty()) return p;
    for (const fs::path& dir : {fs::path(launcher::envVar(L"ProgramFiles")) / L"Zig", fs::path(launcher::envVar(L"LOCALAPPDATA")) / L"Programs" / L"Zig"}) {
        std::error_code ec;
        if (const fs::path p = dir / L"zig.exe"; fs::is_regular_file(p, ec)) return p.wstring();
    }
    return {};
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    static const launcher::Runtime rt{findZig, "Zig が見つかりません。https://ziglang.org/download/ から Zig を入れて、PATH に足してください"};
    return launcher::run(rt, argc, argv);
}
