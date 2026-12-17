// 標準のシェルを選ぶ
#include <system_error>

#include "terminal/terminal_view.h"

namespace terminal {

namespace {

std::filesystem::path under(const core::Environment& env, const wchar_t* variable, const wchar_t* relative) {
    const auto it = env.find(variable);
    if (it == env.end() || it->second.empty()) return {};
    return std::filesystem::path(it->second) / relative;
}

bool isFile(const std::filesystem::path& p) {
    std::error_code ec;
    return !p.empty() && std::filesystem::exists(p, ec);
}

}  // namespace

project::LaunchSpec defaultShell(const core::Environment& env, const std::filesystem::path& cwd) {
    project::LaunchSpec spec;
    spec.exe = core::findOnPath(env, L"pwsh.exe");
    if (spec.exe.empty()) {
        spec.exe = under(env, L"ProgramFiles", L"PowerShell\\7\\pwsh.exe");
        if (!isFile(spec.exe)) spec.exe = under(env, L"SystemRoot", L"System32\\WindowsPowerShell\\v1.0\\powershell.exe");
    }
    spec.args = {L"-NoLogo"};
    spec.cwd = cwd;
    spec.env = env;
    return spec;
}

}  // namespace terminal
