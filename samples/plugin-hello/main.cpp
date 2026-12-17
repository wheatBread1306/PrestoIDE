#include <windows.h>

#include <cstdio>
#include <string>

#include "presto_plugin.h"

namespace {

constexpr UINT kMsgRpc = WM_APP + 1;

struct AppState {
    HWND hwnd = nullptr;
    presto::Plugin plugin;
    std::string filePath = "(no file)";
    std::string selectedText;
    bool attached = false;
    bool testMode = false;
};

std::wstring toWide(const std::string& utf8) {
    if (utf8.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), n);
    return out;
}

void logStderr(const std::string& line) {
    std::fprintf(stderr, "%s\n", line.c_str());
    std::fflush(stderr);
}

void refreshSelection(AppState& st) {
    st.plugin.callTool("getCurrentSelection", presto::Json::makeObject(), [&st](bool ok, const presto::Json& res) {
        if (!ok) {
            logStderr("selection:error");
            return;
        }
        const auto& content = res["content"];
        if (content.isArray() && !content.array.empty()) {
            presto::Json parsed;
            if (presto::parseJson(content.array[0]["text"].asString(), parsed)) {
                const std::string fp = parsed["filePath"].asString();
                st.filePath = fp.empty() ? "(no file)" : fp;
                st.selectedText = parsed["text"].asString();
                logStderr("selection:" + st.filePath + "|" + st.selectedText);
                if (st.hwnd) InvalidateRect(st.hwnd, nullptr, TRUE);
            }
        }
    });
}

void paintWindow(HWND hwnd, const AppState& st) {
    PAINTSTRUCT ps{};
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc{};
    GetClientRect(hwnd, &rc);

    HBRUSH bg = CreateSolidBrush(RGB(28, 34, 46));
    FillRect(dc, &rc, bg);
    DeleteObject(bg);

    // 上部にアクセント帯を描いて、プラグイン描画がひと目で分かるようにする
    RECT banner = {rc.left, rc.top, rc.right, rc.top + 40};
    HBRUSH accent = CreateSolidBrush(RGB(53, 116, 240));
    FillRect(dc, &banner, accent);
    DeleteObject(accent);

    SetBkMode(dc, TRANSPARENT);
    HFONT font = CreateFontW(-18, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                             CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    HGDIOBJ oldFont = SelectObject(dc, font);

    SetTextColor(dc, RGB(245, 248, 255));
    RECT titleRect = {rc.left + 16, rc.top + 8, rc.right - 16, rc.top + 36};
    const std::wstring title = L"PrestoIDE Hello Plugin";
    DrawTextW(dc, title.c_str(), static_cast<int>(title.size()), &titleRect, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    HFONT bodyFont = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                 CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_MODERN, L"Consolas");
    SelectObject(dc, bodyFont);
    SetTextColor(dc, RGB(223, 225, 229));

    RECT bodyRect = {rc.left + 16, rc.top + 56, rc.right - 16, rc.bottom - 16};
    const std::wstring body = L"File: " + toWide(st.filePath) + L"\n\nSelection:\n" +
                              (st.selectedText.empty() ? L"(empty)" : toWide(st.selectedText));
    DrawTextW(dc, body.c_str(), static_cast<int>(body.size()), &bodyRect, DT_LEFT | DT_WORDBREAK);

    SelectObject(dc, oldFont);
    DeleteObject(bodyFont);
    DeleteObject(font);
    EndPaint(hwnd, &ps);
}

LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<AppState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }
    if (!st) return DefWindowProcW(hwnd, msg, wp, lp);
    if (msg == kMsgRpc) {
        st->plugin.poll();
        return 0;
    }
    if (msg == WM_PAINT) {
        paintWindow(hwnd, *st);
        return 0;
    }
    if (msg == WM_ERASEBKGND) {
        return 1;
    }
    if (msg == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = wndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"PrestoPluginHelloWindow";
    RegisterClassExW(&wc);

    AppState st;
    wchar_t envBuf[16]{};
    st.testMode = GetEnvironmentVariableW(L"PRESTOIDE_PLUGIN_TEST", envBuf, 16) > 0 && std::wstring(envBuf) == L"1";

    st.hwnd = CreateWindowExW(0, wc.lpszClassName, L"Hello Plugin", WS_POPUP, 0, 0, 640, 480, nullptr, nullptr, hInst, &st);

    st.plugin.onCommand([&](const std::string& id) {
        logStderr("command:" + id);
        if (id == "show" || id == "refresh") {
            if (!st.attached) {
                st.attached = true;
                st.plugin.attachWindow(st.hwnd, "Hello プラグイン");
            }
            refreshSelection(st);
        } else if (id == "hang" && st.testMode) {
            logStderr("hanging");
            Sleep(60000);
        }
    });

    st.plugin.onShutdown([&] {
        logStderr("shutdown");
        if (st.hwnd) PostMessageW(st.hwnd, WM_CLOSE, 0, 0);
        else PostQuitMessage(0);
    });

    st.plugin.start(st.hwnd, kMsgRpc, "plugin-hello", "0.1.0");

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    st.plugin.stop();
    return 0;
}
