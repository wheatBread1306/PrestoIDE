#include <windows.h>

#include <objbase.h>
#include <shellapi.h>

#include <algorithm>
#include <exception>
#include <filesystem>
#include <string>
#include <vector>

#include "app/main_window.h"
#include "app/warmup.h"
#include "core/files.h"
#include "core/i18n.h"
#include "core/text.h"
#include "mcp/bridge.h"

namespace {

std::vector<std::wstring> commandLineArgs() {
    int count = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &count);
    std::vector<std::wstring> out;
    if (argv) {
        for (int i = 1; i < count; ++i) out.emplace_back(argv[i]);
        LocalFree(argv);
    }
    return out;
}

}  // namespace

int WINAPI wWinMain(_In_ HINSTANCE, _In_opt_ HINSTANCE, _In_ PWSTR, _In_ int) {
    const auto args = commandLineArgs();
    if (std::ranges::any_of(args, [](const std::wstring& a) { return a == L"--mcp"; })) {
        std::error_code ec;
        const auto cwd = std::filesystem::current_path(ec);
        return mcp::runBridge(cwd);
    }
    app::warmUpDrawing();
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    int code = 1;
    HANDLE instance = nullptr;
    try {
        ui::initDarkMode();
        const std::wstring instName = app::windowInstanceName(core::dataDir());
        instance = CreateEventW(nullptr, TRUE, FALSE, instName.c_str());
        const bool otherWindowOpen = instance && GetLastError() == ERROR_ALREADY_EXISTS;
        json::Value state = app::loadState();
        core::setLanguage(core::detectLanguage(state["language"].str()));
        auto target = app::chooseStartupTarget(args, state, otherWindowOpen);
        HANDLE passed = instance;
        instance = nullptr;
        app::MainWindow window(std::move(target), std::move(state), passed);
        code = window.run();
    } catch (const std::exception& e) {
        if (instance) CloseHandle(instance);
        // 暗いウィンドウを作れる状態とは限らないので、ここだけは標準のウィンドウで知らせる
        MessageBoxW(nullptr, core::toWide(core::trf("起動できません: {}", e.what())).c_str(), L"PrestoIDE", MB_ICONERROR);
    }
    if (SUCCEEDED(com)) CoUninitialize();
    return code;
}
