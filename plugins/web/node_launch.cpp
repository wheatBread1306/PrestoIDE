// web プラグインが同梱する node の起動役。探す順は PATH の node.exe、環境変数 EMSDK、%USERPROFILE%\emsdk の node
#include <windows.h>

#include <algorithm>
#include <cwctype>
#include <filesystem>

#include "launcher/launcher.h"

namespace {

namespace fs = std::filesystem;

std::wstring lower(std::wstring s) {
    std::ranges::transform(s, s.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return s;
}

// emsdk の node\<版>\bin\node.exe。名前が最後の版
std::wstring findInEmsdk(const fs::path& emsdkDir) {
    std::error_code ec;
    const fs::path nodeRoot = emsdkDir / L"node";
    if (!fs::is_directory(nodeRoot, ec)) return {};
    std::vector<fs::path> versions;
    for (const auto& entry : fs::directory_iterator(nodeRoot, ec)) {
        if (ec) break;
        if (entry.is_directory(ec)) versions.push_back(entry.path());
    }
    std::ranges::sort(versions, [](const fs::path& a, const fs::path& b) {
        return lower(a.filename().wstring()) < lower(b.filename().wstring());
    });
    for (auto it = versions.rbegin(); it != versions.rend(); ++it) {
        const fs::path candidate = *it / L"bin" / L"node.exe";
        if (fs::is_regular_file(candidate, ec)) return candidate.wstring();
    }
    return {};
}

std::wstring findNode() {
    if (auto p = launcher::findOnPath(L"node.exe"); !p.empty()) return p;
    if (const auto emsdk = launcher::envVar(L"EMSDK"); !emsdk.empty())
        if (auto p = findInEmsdk(emsdk); !p.empty()) return p;
    if (const auto profile = launcher::envVar(L"USERPROFILE"); !profile.empty())
        if (auto p = findInEmsdk(fs::path(profile) / L"emsdk"); !p.empty()) return p;
    return {};
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    static const launcher::Runtime rt{findNode, "Node.js が見つかりません。https://nodejs.org から入れてください"};
    return launcher::run(rt, argc, argv);
}
