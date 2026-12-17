// View の正解テスト。見えないウィンドウに作り、メッセージだけで操作し、WM_PRINTCLIENT で描画結果を調べる
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <windows.h>

#include <doctest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "core/process.h"
#include "core/text.h"
#include "terminal/terminal_view.h"

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

namespace {
constexpr UINT kTask = WM_APP + 1;

LRESULT CALLBACK hostProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == kTask) {
        std::unique_ptr<core::Task> t(reinterpret_cast<core::Task*>(l));
        (*t)();
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

// COLORREF を DIB の 1 画素 (0x00RRGGBB) に
DWORD pixel(COLORREF c) { return RGB(GetBValue(c), GetGValue(c), GetRValue(c)); }

struct Image {
    int w = 0, h = 0;
    std::vector<DWORD> px;
    DWORD at(int x, int y) const { return px[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)] & 0xFFFFFF; }
    RECT bounds(COLORREF c) const {  // 色が一致する範囲。無ければ幅 0
        RECT r{w, h, 0, 0};
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                if (at(x, y) == pixel(c)) {
                    r.left = std::min<LONG>(r.left, x), r.top = std::min<LONG>(r.top, y);
                    r.right = std::max<LONG>(r.right, x + 1), r.bottom = std::max<LONG>(r.bottom, y + 1);
                }
        return r.right == 0 ? RECT{} : r;
    }
    int count(COLORREF c) const {
        return static_cast<int>(std::count_if(px.begin(), px.end(), [&](DWORD p) { return (p & 0xFFFFFF) == pixel(c); }));
    }
};

struct Host {
    HWND parent;
    terminal::Theme theme;
    std::unique_ptr<terminal::View> view;
    std::string title;
    int exits = 0, exitCode = -1;
    std::filesystem::path opened;
    int line = 0, col = 0;
    double longestMs = 0;  // 1 つのメッセージにかかった最長の時間

    explicit Host(int w = 900, int h = 400) {
        static const ATOM cls = [] {
            WNDCLASSW c{};
            c.lpfnWndProc = hostProc;
            c.lpszClassName = L"terminal_view_test";
            c.hInstance = GetModuleHandleW(nullptr);
            return RegisterClassW(&c);
        }();
        parent = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, MAKEINTATOM(cls), L"", WS_POPUP, -5000, -5000, w, h,
                                 nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        REQUIRE(parent);
        terminal::Events e;
        e.onTitle = [this](std::string t) { title = std::move(t); };
        e.onExit = [this](int c) { ++exits, exitCode = c; };
        e.filterKey = [](UINT vk, bool, bool, bool) { return vk == VK_F5; };
        e.onOpenFile = [this](std::filesystem::path p, int l, int c) { opened = std::move(p), line = l, col = c; };
        view = terminal::View::create(
            parent, theme,
            [target = parent](core::Task t) {
                auto* p = new core::Task(std::move(t));
                if (!PostMessageW(target, kTask, 0, reinterpret_cast<LPARAM>(p))) delete p;
            },
            std::move(e));
        REQUIRE(view);
        REQUIRE(GetParent(view->hwnd()) == parent);
        SetWindowPos(view->hwnd(), nullptr, 0, 0, w, h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
    ~Host() {
        view.reset();
        pump(50ms);
        DestroyWindow(parent);
    }
    template <class P>
    bool until(P p, std::chrono::milliseconds limit = 15s) {
        const auto end = Clock::now() + limit;
        while (!p()) {
            if (Clock::now() > end) return false;
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
            MSG m;
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
                const auto t = Clock::now();
                TranslateMessage(&m);
                DispatchMessageW(&m);
                longestMs = std::max(longestMs, std::chrono::duration<double, std::milli>(Clock::now() - t).count());
                if (Clock::now() > end) break;
            }
        }
        return true;
    }
    void pump(std::chrono::milliseconds d) {
        until([] { return false; }, d);
    }
    bool has(const std::string& s) const { return view->text().find(s) != std::string::npos; }
    Image image() {
        RECT rc;
        GetClientRect(view->hwnd(), &rc);
        Image im{rc.right, rc.bottom, {}};
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof bi.bmiHeader;
        bi.bmiHeader.biWidth = im.w;
        bi.bmiHeader.biHeight = -im.h;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        void* bits = nullptr;
        HDC dc = CreateCompatibleDC(nullptr);
        HBITMAP bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        HGDIOBJ old = SelectObject(dc, bm);
        SendMessageW(view->hwnd(), WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT);
        GdiFlush();
        const auto* p = static_cast<const DWORD*>(bits);
        im.px.assign(p, p + static_cast<size_t>(im.w) * static_cast<size_t>(im.h));
        SelectObject(dc, old);
        DeleteObject(bm);
        DeleteDC(dc);
        return im;
    }
    // GetKeyState に見せる状態。このスレッドだけで、実際のキーには影響しない
    static void hold(bool ctrl) {
        BYTE st[256] = {};
        if (ctrl) st[VK_CONTROL] = st[VK_LCONTROL] = 0x80;
        SetKeyboardState(st);
    }
    void key(UINT vk, bool ctrl = false) {
        hold(ctrl);
        const LPARAM scan = static_cast<LPARAM>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC)) << 16;
        SendMessageW(view->hwnd(), WM_KEYDOWN, vk, scan | 1);
        SendMessageW(view->hwnd(), WM_KEYUP, vk, scan | 1 | (3LL << 30));
        hold(false);
    }
    void chars(const std::wstring& s) {
        for (wchar_t c : s) SendMessageW(view->hwnd(), WM_CHAR, c, 1);
    }
};

project::LaunchSpec cmdSpec(std::vector<std::wstring> args,
                            std::filesystem::path cwd = std::filesystem::temp_directory_path()) {
    project::LaunchSpec s;
    s.env = core::currentEnvironment();
    s.exe = std::filesystem::path(s.env[L"SystemRoot"]) / L"System32" / L"cmd.exe";
    s.args = std::move(args);
    s.cwd = std::move(cwd);
    return s;
}
LONG width(const RECT& r) { return r.right - r.left; }
LONG height(const RECT& r) { return r.bottom - r.top; }
}  // namespace

TEST_CASE("始める、打つ、終わる、もう一度始める") {
    Host h;
    CHECK_FALSE(h.view->running());
    std::string error;
    const auto t = Clock::now();
    REQUIRE_MESSAGE(h.view->start(cmdSpec({L"/d", L"/q", L"/k", L"prompt $g"}), &error), error);
    CHECK(Clock::now() - t < 500ms);
    CHECK(h.view->running());
    h.view->sendText("echo one 日本語\r");
    CHECK(h.until([&] { return h.has("\none 日本語"); }));
    h.chars(L"echo two あ");
    h.key(VK_RETURN);
    CHECK(h.until([&] { return h.has("\ntwo あ"); }));
    h.chars(L"exit 3");
    h.key(VK_RETURN);
    REQUIRE(h.until([&] { return h.exits > 0; }));
    CHECK(h.exits == 1);
    CHECK(h.exitCode == 3);
    CHECK_FALSE(h.view->running());
    h.view->print("\n終了コード 3\n次\n");
    CHECK(h.has("終了コード 3\n次"));
    REQUIRE(h.view->start(cmdSpec({L"/d", L"/c", L"echo second"})));
    CHECK(h.until([&] { return h.exits == 2; }));
    CHECK(h.has("second"));
    CHECK(h.has("終了コード 3"));  // 前の画面は残る
    CHECK(h.has("one 日本語"));
    h.view->clear();
    CHECK_FALSE(h.has("one 日本語"));
}

TEST_CASE("起動できないとき") {
    Host h;
    auto spec = cmdSpec({});
    spec.exe = L"C:\\無い\\x.exe";
    std::string error;
    CHECK_FALSE(h.view->start(spec, &error));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(h.view->running());
    h.pump(100ms);
    CHECK(h.exits == 0);
}

TEST_CASE("Ctrl+C は選択がなければプログラムへ、親のキーは渡さない") {
    Host h;
    REQUIRE(h.view->start(cmdSpec({L"/d", L"/q", L"/k", L"prompt $g"})));
    h.view->sendText("ping -n 60 127.0.0.1\r");
    REQUIRE(h.until([&] { return h.has("TTL="); }));
    h.key('C', true);
    h.pump(500ms);
    h.view->sendText("echo AFTER\r");
    CHECK(h.until([&] { return h.has("\nAFTER"); }, 8s));
    h.key(VK_F5);
    h.pump(200ms);
    CHECK_FALSE(h.has("[15~"));
}

TEST_CASE("kill と実行中の破棄") {
    Host h;
    REQUIRE(h.view->start(cmdSpec({L"/d", L"/c", L"ping -n 60 127.0.0.1"})));
    REQUIRE(h.until([&] { return h.has("TTL="); }));
    h.view->kill();
    CHECK(h.until([&] { return h.exits == 1; }, 5s));
    REQUIRE(h.view->start(cmdSpec({L"/d", L"/c", L"for /l %i in (1,0,2) do @echo aaaaaaaaaaaaaaaaaaaaaaaaa"})));
    h.pump(500ms);
    REQUIRE(h.view->start(cmdSpec({L"/d", L"/c", L"echo next"})));  // 動いているものを終わらせて始める
    CHECK(h.until([&] { return h.has("next"); }));
    REQUIRE(h.view->start(cmdSpec({L"/d", L"/c", L"for /l %i in (1,0,2) do @echo bbbbbbbbbbbbbbbbbbbbbbbbb"})));
    h.pump(300ms);
    const auto t = Clock::now();
    h.view.reset();
    CHECK(Clock::now() - t < 300ms);
    h.pump(300ms);  // 破棄の後に届く知らせで落ちない
}

TEST_CASE("大量の出力の間も UI スレッドが詰まらない") {
    Host h;
    REQUIRE(h.view->start(cmdSpec({L"/d", L"/c", L"for /l %i in (1,1,20000) do @echo line%i 01234567890123456789"})));
    h.pump(200ms);
    h.longestMs = 0;
    CHECK(h.until([&] { return h.exits == 1; }, 60s));
    CHECK(h.has("line20000 "));
    MESSAGE("最長のメッセージ処理: ", h.longestMs, " ms");
    CHECK(h.longestMs < 60);
}

TEST_CASE("描画: 背景、全角の幅、罫線のつながり、反転、24bit 色") {
    Host h;
    h.view->print("\x1b[?25l\x1b[41m          \x1b[m\r\n");
    Image im = h.image();
    const RECT red = im.bounds(h.theme.ansi[1]);
    REQUIRE(width(red) > 0);
    CHECK(width(red) % 10 == 0);  // セルは整数ピクセル
    const LONG cw = width(red) / 10, ch = height(red);
    CHECK(cw >= 6);
    CHECK(ch > cw);
    CHECK(im.count(h.theme.ansi[1]) == width(red) * ch);

    h.view->print("\x1b[48;2;1;200;3m日…😀\x1b[m|\r\n");
    im = h.image();
    const RECT green = im.bounds(RGB(1, 200, 3));
    CHECK(width(green) == cw * 5);
    CHECK(green.top == red.bottom);  // 行の間に隙間がない
    CHECK(height(green) == ch);      // 代替フォントでも行の高さは変わらない

    const COLORREF magenta = RGB(250, 1, 250);
    h.view->print("\x1b[38;2;250;1;250m│\r\n│\r\n│\r\n──\r\n████\x1b[m\r\n");
    im = h.image();
    int longest = 0;
    for (int x = red.left; x < red.left + cw; ++x) {
        int run = 0;
        for (int y = green.bottom; y < green.bottom + ch * 3; ++y) {
            run = im.at(x, y) == pixel(magenta) ? run + 1 : 0;
            longest = std::max(longest, run);
        }
    }
    CHECK(longest == ch * 3);  // 縦線が 3 行つながる
    const int blockY = green.bottom + ch * 4 + ch / 2;
    for (int x = red.left; x < red.left + cw * 4; ++x) REQUIRE(im.at(x, blockY) == pixel(magenta));

    const int before = im.count(h.theme.fg);
    h.view->print("\x1b[7m     \x1b[m\r\n");
    CHECK(h.image().count(h.theme.fg) >= before + cw * ch * 5);
}

TEST_CASE("描画: 文字が見え、カーソルが出る") {
    Host h;
    const Image first = h.image();
    CHECK(first.at(first.w - 30, first.h - 2) == pixel(h.theme.bg));
    auto ink = [&] {
        const Image i = h.image();
        return i.w * i.h - i.count(h.theme.bg);
    };
    h.view->print("\x1b[?25l");
    const int blank = ink();
    h.view->print("\x1b[?25h");
    CHECK(ink() > blank);  // フォーカスがなくても枠は出る
    h.view->print("\x1b[?25lMMMM");
    const int ascii = ink();
    CHECK(ascii > blank + 100);
    h.view->print("漢字漢字");
    const int plain = ink();
    CHECK(plain > ascii + 100);
    h.view->print("\x1b[4m          ");
    CHECK(ink() > plain + 50);  // 下線
}

TEST_CASE("大きさを変えても動く") {
    Host h;
    REQUIRE(h.view->start(cmdSpec({L"/d", L"/q", L"/k", L"prompt $g"})));
    for (auto [w, ht] : {std::pair{300, 100}, {1200, 700}, {1, 1}, {0, 0}, {800, 300}}) {
        SetWindowPos(h.view->hwnd(), nullptr, 0, 0, w, ht, SWP_NOZORDER | SWP_NOACTIVATE);
        h.pump(150ms);
    }
    h.view->sendText("echo still\r");
    CHECK(h.until([&] { return h.has("\nstill"); }));
}

TEST_CASE("Ctrl+クリックでファイルを開く") {
    const auto dir = std::filesystem::temp_directory_path() / (L"term_link_" + std::to_wstring(GetCurrentProcessId()));
    std::filesystem::create_directories(dir / L"src");
    std::ofstream(dir / L"src" / L"a.cpp") << "x";
    Host h;
    REQUIRE(h.view->start(cmdSpec({L"/d", L"/c", L"exit"}, dir)));
    REQUIRE(h.until([&] { return h.exits == 1; }));
    auto click = [&](COLORREF c) {
        const RECT r = h.image().bounds(c);
        REQUIRE(width(r) > 0);
        const LPARAM at = MAKELPARAM((r.left + r.right) / 2, (r.top + r.bottom) / 2);
        Host::hold(true);
        SendMessageW(h.view->hwnd(), WM_LBUTTONDOWN, MK_LBUTTON | MK_CONTROL, at);
        SendMessageW(h.view->hwnd(), WM_LBUTTONUP, MK_CONTROL, at);
        Host::hold(false);
        h.pump(50ms);
    };
    h.view->print("\x1b[?25l\x1b[41mnone/b.cpp:1:1\x1b[m \x1b[42msrc/a.cpp:12:3\x1b[m: error\r\n");
    click(h.theme.ansi[1]);
    CHECK(h.opened.empty());  // 無いファイルでは呼ばない
    click(h.theme.ansi[2]);
    CHECK(core::samePath(h.opened, dir / L"src" / L"a.cpp"));
    CHECK(h.line == 12);
    CHECK(h.col == 3);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

TEST_CASE("タイトル") {
    Host h;
    REQUIRE(h.view->start(cmdSpec({L"/d", L"/q", L"/k", L"title 題名テスト"})));
    CHECK(h.until([&] { return h.title.find("題名テスト") != std::string::npos; }));
}
