// ターミナル部品だけを手で触るためのウィンドウ
//   terminal_window.exe [フォルダ]
// 終わったら終了コードを出し、Enter でもう一度始める。Ctrl+クリックしたファイルはタイトルに出す
#include <windows.h>
#include <shellapi.h>

#include <filesystem>
#include <memory>
#include <string>

#include "core/process.h"
#include "core/text.h"
#include "terminal/terminal_view.h"

namespace {
constexpr UINT kTask = WM_APP + 1;

std::unique_ptr<terminal::View> g_view;
std::filesystem::path g_folder;

void startShell() {
    std::string error;
    if (!g_view->start(terminal::defaultShell(core::currentEnvironment(), g_folder), &error))
        g_view->print("\n" + error + "\nEnter でもう一度始めます\n");
}

LRESULT CALLBACK wndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
        case kTask: {
            const std::unique_ptr<core::Task> t(reinterpret_cast<core::Task*>(l));
            (*t)();
            return 0;
        }
        case WM_SIZE:
            if (g_view) SetWindowPos(g_view->hwnd(), nullptr, 0, 0, LOWORD(l), HIWORD(l), SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        case WM_SETFOCUS:
            if (g_view) SetFocus(g_view->hwnd());
            return 0;
        case WM_DPICHANGED: {
            const auto* r = reinterpret_cast<const RECT*>(l);
            SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_DESTROY:
            g_view.reset();
            PostQuitMessage(0);
            return 0;
        default: return DefWindowProcW(h, m, w, l);
    }
}

core::Post postTo(HWND target) {
    return [target](core::Task t) {
        auto* p = new core::Task(std::move(t));
        if (!PostMessageW(target, kTask, 0, reinterpret_cast<LPARAM>(p))) delete p;
    };
}
}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    int argc = 0;
    if (wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
        if (argc > 1) g_folder = argv[1];
        LocalFree(argv);
    }
    std::error_code ec;
    g_folder = std::filesystem::absolute(g_folder.empty() ? std::filesystem::path(L".") : g_folder, ec);

    WNDCLASSW c{};
    c.lpfnWndProc = wndProc;
    c.hInstance = instance;
    c.lpszClassName = L"terminal_window";
    c.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassW(&c);
    HWND h = CreateWindowExW(0, c.lpszClassName, L"ターミナル", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT,
                             CW_USEDEFAULT, 1100, 650, nullptr, nullptr, instance, nullptr);
    if (!h) return 1;

    const core::Post post = postTo(h);
    terminal::Events e;
    e.onTitle = [h](const std::string& t) { SetWindowTextW(h, core::toWide(t).c_str()); };
    e.onExit = [](int code) {
        g_view->print("\n終了コード " + std::to_string(code) + "。Enter でもう一度始めます\n");
    };
    e.filterKey = [post](UINT vk, bool, bool, bool) {
        if (vk != VK_RETURN || g_view->running()) return false;
        post([] {
            if (g_view && !g_view->running()) startShell();
        });
        return true;
    };
    e.onOpenFile = [h](const std::filesystem::path& file, int line, int col) {
        const std::wstring at = L":" + std::to_wstring(line) + L":" + std::to_wstring(col);
        SetWindowTextW(h, (file.wstring() + at).c_str());
    };
    g_view = terminal::View::create(h, terminal::Theme{}, post, std::move(e));
    if (!g_view) return 1;
    RECT rc;
    GetClientRect(h, &rc);
    SetWindowPos(g_view->hwnd(), nullptr, 0, 0, rc.right, rc.bottom, SWP_NOZORDER | SWP_NOACTIVATE);
    startShell();
    ShowWindow(h, show);

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return static_cast<int>(m.wParam);
}
