// U0: 共通部品。隠さないウィンドウを前面化せずに出し、自分のウィンドウへのメッセージだけで操作する (マウスやキーボードは動かさない)。
// 環境変数 UI_SHOTS にフォルダを入れると、PrintWindow の画像 (BMP) をそこへ出す
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "ui/canvas.cpp"
#include "ui/controls.cpp"
#include "ui/file_kind.cpp"
#include "ui/fuzzy.cpp"
#include "ui/keys.cpp"
#include "ui/list_view.cpp"
#include "ui/theme.cpp"
#include "ui/widget.cpp"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <thread>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "uxtheme.lib")
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='amd64' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace {

void pump() {
    MSG m;
    while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
}

bool pumpUntil(const std::function<bool()>& done, int ms = 3000) {
    const auto end = GetTickCount64() + ms;
    while (!done()) {
        if (GetTickCount64() > end) return false;
        pump();
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
    }
    return true;
}

struct Pixels {
    int w = 0, h = 0;
    std::vector<uint32_t> data;
    uint32_t at(int x, int y) const { return data[static_cast<size_t>(y) * w + x] & 0xFFFFFF; }
};

// draw に渡した DC に描かせて読み出す
Pixels grab(int w, int h, const std::function<void(HDC)>& draw) {
    Pixels p{w, h, std::vector<uint32_t>(static_cast<size_t>(w) * h)};
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    void* bits = nullptr;
    const HDC dc = CreateCompatibleDC(nullptr);
    const HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    const auto old = SelectObject(dc, bmp);
    draw(dc);
    GdiFlush();
    std::copy_n(static_cast<uint32_t*>(bits), p.data.size(), p.data.data());
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
    return p;
}

Pixels capture(HWND h) {
    RECT rc{};
    GetWindowRect(h, &rc);
    return grab(rc.right - rc.left, rc.bottom - rc.top, [&](HDC dc) { PrintWindow(h, dc, 2 /* PW_RENDERFULLCONTENT */); });
}

void shot(HWND h, const std::string& name) {
    char dir[MAX_PATH]{};
    if (!GetEnvironmentVariableA("UI_SHOTS", dir, MAX_PATH)) return;
    if (GetWindowThreadProcessId(h, nullptr) == GetCurrentThreadId()) pump();
    Sleep(250);  // 画面の合成に届くまで少し待つ
    std::filesystem::create_directories(dir);
    const auto p = capture(h);
    BITMAPFILEHEADER fh{0x4D42, static_cast<DWORD>(54 + p.data.size() * 4), 0, 0, 54};
    const BITMAPINFOHEADER ih{sizeof(BITMAPINFOHEADER), p.w, -p.h, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    std::ofstream f(std::filesystem::path(dir) / (name + ".bmp"), std::ios::binary);
    f.write(reinterpret_cast<const char*>(&fh), sizeof fh);
    f.write(reinterpret_cast<const char*>(&ih), sizeof ih);
    f.write(reinterpret_cast<const char*>(p.data.data()), static_cast<std::streamsize>(p.data.size() * 4));
}

// 部品を載せる、ふつうのトップレベルのウィンドウ
struct Host {
    HWND hwnd;
    explicit Host(int w = 700, int h = 420) {
        static const bool ready = [] {
            SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
            ui::initDarkMode();
            WNDCLASSW wc{};
            wc.lpfnWndProc = DefWindowProcW;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.lpszClassName = L"UiWidgetsTest";
            return RegisterClassW(&wc) != 0;
        }();
        REQUIRE(ready);
        hwnd = CreateWindowExW(0, L"UiWidgetsTest", L"部品の確認", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, 80, 80, w, h, nullptr, nullptr,
                               GetModuleHandleW(nullptr), nullptr);
        ui::darkTitleBar(hwnd);
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    }
    ~Host() {
        if (IsWindow(hwnd)) DestroyWindow(hwnd);
        pump();
    }
    RECT area() const {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        return rc;
    }
};

LPARAM at(const ui::Widget& w, float x, float y) { return MAKELPARAM(w.px(x), w.px(y)); }

struct Probe : ui::Widget {
    using Widget::Widget;
    std::vector<std::string> log;
    std::function<void(ui::Canvas&)> draw;
    std::function<void()> onKey;
    bool fail = false;
    ui::MouseEvent last;
    void paint(ui::Canvas& c) override {
        log.push_back("paint");
        if (fail) {
            c.pushClip({0, 0, 10, 10});
            throw std::runtime_error("描けない");
        }
        c.fill(client(), ui::theme::panelBg);
        if (draw) draw(c);
    }
    void layout() override { log.push_back("layout"); }
    void mouse(const ui::MouseEvent& e) override { last = e; }
    bool key(const ui::KeyChord& k) override {
        log.push_back(ui::chordText(k));
        if (onKey) onKey();
        return k.vk != VK_F5;
    }
    void character(wchar_t c) override { log.push_back(std::string("char ") + static_cast<char>(c)); }
    void scrolled() override { log.push_back("scrolled"); }
    void onTimer(UINT_PTR id) override {
        log.push_back("timer " + std::to_string(id));
        stopTimer(id);
    }
    int seen(const std::string& s) const { return static_cast<int>(std::count(log.begin(), log.end(), s)); }
};

}  // namespace

TEST_CASE("Widget: 描画、入力、スクロール") {
    Host host;
    Probe w(host.hwnd, {.focusable = true, .vscroll = true});
    w.setBounds(host.area());
    w.draw = [&](ui::Canvas& c) {
        using namespace ui;
        c.fill({10, 10, 40, 40}, theme::accent);
        c.frame({60, 10, 40, 40}, theme::error, 4);
        c.line(110, 10, 110, 50, theme::ok);
        c.line(120, 10, 160, 50, theme::warning, 2);
        c.arc(190, 30, 7.5f, 45, 270, theme::ok, 2);
        float y = 60;
        for (const Font f : {Font::Ui, Font::UiBold, Font::UiSmall, Font::Title, Font::Code}) {
            c.text("main.cpp を開く Ag|日本語 0O1l -> 😀", {10, y, 400, 24}, theme::text, f);
            y += 24;
        }
        c.text("とても長いので途中で省略される名前 very_long_file_name.cpp", {10, y, 180, 24}, theme::text);
        c.text("右寄せ", {200, y, 100, 24}, theme::textDim, Font::Ui, Align::Right);
        y += 28;
        float x = 10;
        for (const Icon i : {Icon::Play, Icon::Bug, Icon::Build, Icon::Stop, Icon::Pause, Icon::Folder, Icon::FolderOpen, Icon::File, Icon::Code,
                             Icon::Close, Icon::Add, Icon::Refresh, Icon::Search, Icon::Terminal, Icon::ChevronRight, Icon::ChevronDown, Icon::Error,
                             Icon::Warning, Icon::Info, Icon::Check}) {
            c.icon(i, {x, y, 22, 22}, theme::text);
            x += 22;
        }
        y += 30;
        const float used = c.paragraph("折り返しの確認。C:\\とても\\長い\\パス\\aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.cpp\n2 行目", {10, y, 200, 100}, theme::text);
        CHECK(used == measureParagraph("折り返しの確認。C:\\とても\\長い\\パス\\aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.cpp\n2 行目", 200));
        CHECK(used > 40);
    };
    pump();
    CHECK(w.seen("layout") >= 1);
    CHECK(w.seen("paint") >= 1);
    MESSAGE("表示の倍率 " << w.scale());
    shot(host.hwnd, "canvas");

    const auto area = host.area();
    const auto printed = grab(area.right, area.bottom, [&](HDC dc) { SendMessageW(w.hwnd(), WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT); });
    CHECK(printed.at(w.px(30), w.px(30)) == ui::theme::accent.rgb);
    CHECK(printed.at(w.px(4), w.px(4)) == ui::theme::panelBg.rgb);

    w.focus();
    CHECK(w.focused());
    SendMessageW(w.hwnd(), WM_KEYDOWN, VK_DOWN, 0);
    SendMessageW(w.hwnd(), WM_KEYDOWN, VK_CONTROL, 0);
    SendMessageW(w.hwnd(), WM_CHAR, 'x', 0);
    CHECK(w.seen("Down") == 1);
    CHECK(w.seen("") == 0);
    CHECK(w.seen("char x") == 1);

    SendMessageW(w.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, at(w, 20, 30));
    CHECK(w.last.kind == ui::MouseEvent::Kind::Down);
    CHECK(w.last.x == doctest::Approx(20).epsilon(0.05));
    CHECK(GetCapture() == w.hwnd());
    SendMessageW(w.hwnd(), WM_LBUTTONUP, 0, at(w, 20, 30));
    CHECK(GetCapture() == nullptr);

    w.setScroll(10000, 100, 0);
    CHECK(w.scrollPos() == 0);
    SendMessageW(w.hwnd(), WM_VSCROLL, SB_LINEDOWN, 0);
    CHECK(w.scrollPos() == ui::theme::rowHeight);
    SendMessageW(w.hwnd(), WM_MOUSEWHEEL, MAKEWPARAM(0, -WHEEL_DELTA), 0);
    CHECK(w.scrollPos() > ui::theme::rowHeight);
    CHECK(w.seen("scrolled") == 2);
    w.setScroll(10000, 100, 1e9f);
    CHECK(w.scrollPos() == 9900);
    w.setScroll(50, 100, 10);
    CHECK(w.scrollPos() == 0);

    w.startTimer(7, 10);
    CHECK(pumpUntil([&] { return w.seen("timer 7") == 1; }));
}

TEST_CASE("Widget: 例外と破棄に耐える") {
    Host host;
    Probe bad(host.hwnd);
    bad.setBounds(host.area());
    pump();
    bad.fail = true;
    bad.invalidate();
    pump();  // 例外でも抜けられる
    bad.fail = false;
    const int before = bad.seen("paint");
    bad.invalidate();
    pump();
    CHECK(bad.seen("paint") == before + 1);

    auto dying = std::make_unique<Probe>(host.hwnd, ui::WidgetStyle{.focusable = true});
    const HWND h = dying->hwnd();
    dying->onKey = [&] { dying.reset(); };
    SendMessageW(h, WM_KEYDOWN, VK_F5, 0);  // 自分のキーの処理の中で消える
    CHECK(dying == nullptr);
    CHECK_FALSE(IsWindow(h));

    Probe orphan(host.hwnd);
    DestroyWindow(host.hwnd);  // 親が先に消える
    CHECK(orphan.hwnd() == nullptr);
    orphan.setBounds({0, 0, 10, 10});
    orphan.invalidate();
    orphan.show(true);
    CHECK_FALSE(orphan.visible());
    CHECK_FALSE(orphan.focused());
    CHECK(orphan.client().w == 0);
}

TEST_CASE("ListView: キー、マウス、通知") {
    Host host;
    ui::ListView list(host.hwnd);
    list.setBounds(host.area());
    std::vector<int> selected, activated, menus;
    std::vector<std::pair<int, bool>> toggled, checked;
    list.selectionChanged.connect([&](int i) { selected.push_back(i); });
    list.activated.connect([&](int i) { activated.push_back(i); });
    list.toggled.connect([&](int i, bool open) { toggled.emplace_back(i, open); });
    list.checked.connect([&](int i, bool on) { checked.emplace_back(i, on); });
    list.contextMenu.connect([&](int i, POINT) { menus.push_back(i); });
    const auto press = [&](UINT vk) { SendMessageW(list.hwnd(), WM_KEYDOWN, vk, 0); };

    list.setEmptyText("まだ何もありません");
    pump();
    shot(host.hwnd, "list_empty");

    std::vector<ui::Row> rows(60);
    for (size_t i = 0; i < rows.size(); ++i) rows[i].text = "行 " + std::to_string(i);
    rows[0] = {.expand = ui::Row::Expand::Open, .icon = ui::Icon::FolderOpen, .text = "src", .bold = true};
    rows[1] = {.depth = 1, .expand = ui::Row::Expand::Closed, .icon = ui::Icon::Folder, .text = "ui"};
    rows[2] = {.depth = 1, .icon = ui::Icon::File, .text = "main.cpp", .detail = "S:\\とても長いフォルダの名前\\" + std::string(120, 'x'), .right = "12:34"};
    rows[3] = {.depth = 1, .check = ui::Row::Check::On, .icon = ui::Icon::Code, .text = "選んだ変更.cpp", .right = "M"};
    rows[4] = {.depth = 1, .check = ui::Row::Check::Off, .text = "選んでいない変更.cpp"};
    rows[5] = {.icon = ui::Icon::Error, .iconColor = ui::theme::error, .text = std::string(200, 'w') + "長い本文", .detail = "見えない", .right = "右"};
    rows[6] = {.text = "std::vector<int> v", .code = true, .detail = "{1, 2, 3}"};
    list.setRows(static_cast<int>(rows.size()), [&](int i) { return rows[static_cast<size_t>(i)]; });
    CHECK(list.selected() == -1);
    list.focus();
    press(VK_DOWN);
    CHECK(list.selected() == 0);
    press(VK_RIGHT);  // 開いていれば中へ
    CHECK(list.selected() == 1);
    press(VK_RIGHT);
    CHECK(toggled == std::vector<std::pair<int, bool>>{{1, true}});
    press(VK_LEFT);  // 閉じていれば親へ
    CHECK(list.selected() == 0);
    press(VK_LEFT);
    CHECK(toggled.back() == std::pair{0, false});
    press(VK_RETURN);
    CHECK(activated == std::vector<int>{0});
    press(VK_END);
    CHECK(list.selected() == 59);
    CHECK(list.scrollPos() > 0);
    press(VK_PRIOR);
    CHECK(list.selected() < 59);
    press(VK_HOME);
    CHECK(list.scrollPos() == 0);
    selected.clear();
    press(VK_UP);  // 端では通知しない
    CHECK(selected.empty());

    list.select(3);
    CHECK(selected.empty());
    press(VK_SPACE);
    CHECK(checked == std::vector<std::pair<int, bool>>{{3, false}});
    press(VK_APPS);
    CHECK(menus == std::vector<int>{3});
    pump();
    shot(host.hwnd, "list");

    const auto mouse = [&](UINT m, WPARAM w, float x, int row) { SendMessageW(list.hwnd(), m, w, at(list, x, (static_cast<float>(row) + 0.5f) * 24)); };
    mouse(WM_LBUTTONDOWN, MK_LBUTTON, 200, 2);
    mouse(WM_LBUTTONUP, 0, 200, 2);
    CHECK(selected == std::vector<int>{2});
    CHECK(activated.size() == 1);
    mouse(WM_LBUTTONDBLCLK, MK_LBUTTON, 200, 2);
    mouse(WM_LBUTTONUP, 0, 200, 2);
    CHECK(activated.back() == 2);
    mouse(WM_LBUTTONDOWN, MK_LBUTTON, 32, 1);  // 三角
    mouse(WM_LBUTTONUP, 0, 32, 1);
    CHECK(toggled.back() == std::pair{1, true});
    CHECK(list.selected() == 2);
    mouse(WM_LBUTTONDOWN, MK_LBUTTON, 49, 4);  // チェック
    mouse(WM_LBUTTONUP, 0, 49, 4);
    CHECK(checked.back() == std::pair{4, true});
    mouse(WM_RBUTTONDOWN, MK_RBUTTON, 200, 5);
    mouse(WM_RBUTTONUP, 0, 200, 5);
    CHECK(menus.back() == 5);
    CHECK(list.selected() == 5);

    list.setRows(3, [&](int i) { return rows[static_cast<size_t>(i)]; });
    CHECK(list.selected() == 2);

    // 行のない場所の右クリックは blankContextMenu だけに届き、選択も変えない
    int blanks = 0;
    list.blankContextMenu.connect([&](POINT) { ++blanks; });
    const size_t menusBefore = menus.size();
    mouse(WM_RBUTTONDOWN, MK_RBUTTON, 200, 150);
    mouse(WM_RBUTTONUP, 0, 200, 150);
    CHECK(blanks == 1);
    CHECK(menus.size() == menusBefore);
    CHECK(list.selected() == 2);
    list.setRows(0, nullptr);
    CHECK(list.selected() == -1);
    CHECK(list.rowAt(0).text.empty());
}

TEST_CASE("ListView: 10 万行でも 30ms 以内に描き直す") {
    Host host(1200, 1000);
    ui::ListView list(host.hwnd);
    list.setBounds(host.area());
    int asked = 0;
    list.setRows(100000, [&](int i) {
        ++asked;
        ui::Row r;
        r.icon = ui::Icon::File;
        r.text = "ファイルの名前 " + std::to_string(i) + ".cpp";
        r.detail = "src/とても/深い/フォルダ/" + std::to_string(i);
        r.right = std::to_string(i);
        return r;
    });
    pump();
    asked = 0;
    list.select(50000);
    UpdateWindow(list.hwnd());
    CHECK(asked < 100);
    double best = 1e9, total = 0, again = 1e9;  // 並列のビルドなどで遅れた回を除くため、一番速い回で判定する
    for (int i = 0; i < 40; ++i) {
        const auto start = std::chrono::steady_clock::now();
        if (i % 2 == 0) {
            SendMessageW(list.hwnd(), WM_KEYDOWN, VK_NEXT, 0);  // 全部の行が入れ替わる
        } else {
            list.invalidate();
        }
        UpdateWindow(list.hwnd());
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        (i % 2 == 0 ? best : again) = std::min(i % 2 == 0 ? best : again, ms);
        if (i % 2 == 0) total += ms / 20;
    }
    MESSAGE("ページ送り 最速 " << best << "ms / 平均 " << total << "ms、同じ行の描き直し 最速 " << again << "ms");
#ifdef NDEBUG
    CHECK(best < 30);
#endif
}

TEST_CASE("TextBox") {
    Host host;
    Probe back(host.hwnd);
    back.setBounds(host.area());
    ui::TextBox box(back.hwnd(), "検索する文字"), other(back.hwnd(), "もう 1 つ"), multi(back.hwnd(), "コミットの説明", true);
    const auto put = [&](ui::TextBox& b, float y, float h) { b.setBounds({b.px(20), b.px(y), b.px(360), b.px(y + h)}); };
    put(box, 20, 32);
    put(other, 60, 32);
    put(multi, 100, 90);
    int changes = 0;
    box.changed.connect([&] { ++changes; });
    box.focusInput();
    CHECK(GetFocus() == box.input());
    CHECK(box.focused());
    pump();
    shot(host.hwnd, "textbox_empty");
    for (const wchar_t c : std::wstring(L"日本 ab")) SendMessageW(box.input(), WM_CHAR, c, 0);
    CHECK(box.text() == "日本 ab");
    CHECK(changes == 5);
    box.setText("二つ目\nの行");  // 1 行の欄に改行は入らない
    CHECK(box.text() == "二つ目 の行");
    CHECK(changes == 5);
    const auto withCtrl = [&](ui::TextBox& b, UINT vk) {
        BYTE keys[256]{}, old[256]{};
        GetKeyboardState(old);
        keys[VK_CONTROL] = 0x80;  // このスレッドの中だけの状態
        SetKeyboardState(keys);
        SendMessageW(b.input(), WM_KEYDOWN, vk, 0);
        SetKeyboardState(old);
    };
    withCtrl(box, VK_BACK);
    CHECK(box.text() == "二つ目 ");
    SendMessageW(box.input(), WM_CHAR, 0x7F, 0);
    CHECK(box.text() == "二つ目 ");
    withCtrl(box, 'A');
    SendMessageW(box.input(), WM_KEYDOWN, 'X', 0);
    SendMessageW(box.input(), WM_CHAR, 'x', 0);
    CHECK(box.text() == "x");

    std::vector<std::string> keys;
    box.onKey = [&](const ui::KeyChord& k) {
        keys.push_back(ui::chordText(k));
        return k.vk == VK_RETURN;
    };
    PostMessageW(box.input(), WM_KEYDOWN, VK_RETURN, 0);
    pump();
    CHECK(keys == std::vector<std::string>{"Enter"});
    CHECK(box.text() == "x");
    SendMessageW(box.input(), WM_KEYDOWN, VK_TAB, 0);
    CHECK(GetFocus() == other.input());

    multi.focus();  // Widget のフォーカスも EDIT へ
    CHECK(GetFocus() == multi.input());
    multi.setText("1 行目\n2 行目");
    PostMessageW(multi.input(), WM_KEYDOWN, VK_RETURN, 0);
    pump();
    CHECK(multi.text() == "1 行目\n2 行目\n");
    other.setInvalid(true);
    pump();
    shot(host.hwnd, "textbox");

    auto dying = std::make_unique<ui::TextBox>(back.hwnd());
    const HWND input = dying->input();
    dying->onKey = [&](const ui::KeyChord&) {
        dying.reset();
        return true;
    };
    SendMessageW(input, WM_KEYDOWN, VK_RETURN, 0);
    CHECK_FALSE(IsWindow(input));
}

namespace {

// confirm / prompt は中でメッセージを回すので、開いた後の操作は別スレッドから PostMessage で送る
struct During {
    std::thread thread;
    During(std::function<void(HWND dialog)> act)
        : thread([act = std::move(act)] {
              SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
              for (int i = 0; i < 300; ++i) {
                  HWND found = nullptr;
                  while ((found = FindWindowExW(nullptr, found, L"CppEditorDialog", nullptr)) != nullptr) {
                      DWORD pid = 0;
                      GetWindowThreadProcessId(found, &pid);
                      if (pid == GetCurrentProcessId() && IsWindowVisible(found)) {
                          Sleep(60);
                          act(found);
                          return;
                      }
                  }
                  Sleep(10);
              }
          }) {}
    ~During() { thread.join(); }
};

void postKeys(HWND h, std::initializer_list<UINT> keys) {
    for (const UINT k : keys) PostMessageW(h, WM_KEYDOWN, k, 0);
}

}  // namespace

TEST_CASE("confirm と prompt") {
    Host host;
    Probe editor(host.hwnd, {.focusable = true});
    editor.setBounds(host.area());
    editor.focus();
    const std::vector<std::string> buttons{"保存", "保存しない", "キャンセル"};
    const auto ask = [&](std::function<void(HWND)> act) {
        During d(std::move(act));
        return ui::confirm(editor.hwnd(), "変更を保存しますか？", "main.cpp に保存していない変更があります。\n保存しないと、変更は失われます。", buttons);
    };
    bool ownerEnabled = true;
    CHECK(ask([&](HWND h) {
        ownerEnabled = IsWindowEnabled(host.hwnd) != FALSE;
        shot(h, "confirm");
        postKeys(h, {VK_RETURN});
    }) == 0);
    CHECK_FALSE(ownerEnabled);
    CHECK(IsWindowEnabled(host.hwnd));
    CHECK(GetFocus() == editor.hwnd());
    CHECK(ui::activeDialog() == nullptr);
    CHECK(ask([](HWND h) { postKeys(h, {VK_ESCAPE}); }) == -1);
    CHECK(ask([](HWND h) { postKeys(h, {VK_RIGHT, VK_RETURN}); }) == 1);
    CHECK(ask([](HWND h) { postKeys(h, {VK_LEFT, VK_RETURN}); }) == 2);
    CHECK(ask([](HWND h) { postKeys(h, {VK_TAB, VK_TAB, VK_RETURN}); }) == 2);
    CHECK(ask([](HWND h) { PostMessageW(h, WM_COMMAND, 1, 0); }) == 1);
    CHECK(ask([](HWND h) { PostMessageW(h, WM_CLOSE, 0, 0); }) == -1);
    CHECK(ask([](HWND h) {
        PostMessageW(h, WM_KEYDOWN, VK_RETURN, 1 << 30);  // 押しっぱなしの Enter では答えない
        postKeys(h, {VK_ESCAPE});
    }) == -1);

    std::optional<std::string> name;
    {
        During d([](HWND h) {
            shot(h, "prompt");
            GUITHREADINFO info{};
            info.cbSize = sizeof info;
            GetGUIThreadInfo(GetWindowThreadProcessId(h, nullptr), &info);
            for (const wchar_t c : std::wstring(L"新.h")) PostMessageW(info.hwndFocus, WM_CHAR, c, 0);
            PostMessageW(info.hwndFocus, WM_KEYDOWN, VK_RETURN, 0);
        });
        name = ui::prompt(editor.hwnd(), "新しい名前", "main.cpp");
    }
    CHECK(name == "新.h");  // 最初の内容は選ばれていて、置き換わる
    {
        During d([](HWND h) { postKeys(h, {VK_ESCAPE}); });
        CHECK(ui::prompt(editor.hwnd(), "新しい名前", "main.cpp") == std::nullopt);
    }

    CHECK(ask([](HWND h) { PostThreadMessageW(GetWindowThreadProcessId(h, nullptr), WM_QUIT, 3, 0); }) == -1);
    MSG quit{};
    while (PeekMessageW(&quit, nullptr, 0, 0, PM_REMOVE) && quit.message != WM_QUIT) DispatchMessageW(&quit);
    CHECK(quit.message == WM_QUIT);  // 外側のループに残る
    CHECK(quit.wParam == 3);
}

TEST_CASE("pick") {
    Host host(1000, 700);
    Probe editor(host.hwnd, {.focusable = true});
    editor.setBounds(host.area());
    editor.focus();
    std::vector<ui::PickItem> items;
    for (const char* s : {"src/app/main.cpp", "src/ui/widget.cpp", "src/ui/widget.h", "README.md", "domains.txt"}) {
        items.push_back({s, "フォルダ", "Ctrl+N", ui::Icon::File});
    }
    for (int i = 0; i < 20; ++i) items.push_back({"その他 " + std::to_string(i), "", "", ui::Icon::None});
    std::vector<int> chosen;
    const auto open = [&](ui::PickOptions o = {}) { ui::pick(editor.hwnd(), items, std::move(o), [&](int i) { chosen.push_back(i); }); };
    const auto type = [&](const wchar_t* s) {
        for (; *s; ++s) SendMessageW(GetFocus(), WM_CHAR, *s, 0);
    };
    const auto press = [&](UINT vk) { SendMessageW(GetFocus(), WM_KEYDOWN, vk, 0); };

    open({.placeholder = "ファイル名", .selected = 2});
    REQUIRE(ui::activePick());
    CHECK(ui::activePick()->visible.size() == items.size());
    CHECK(ui::activePick()->selected == 2);
    pump();
    shot(GetAncestor(GetFocus(), GA_ROOT), "pick");
    type(L"main");
    CHECK(ui::activePick()->query == "main");
    CHECK(ui::activePick()->visible == std::vector<std::string>{"src/app/main.cpp", "domains.txt"});
    CHECK(ui::activePick()->selected == 0);
    pump();
    shot(GetAncestor(GetFocus(), GA_ROOT), "pick_filtered");
    press(VK_DOWN);
    press(VK_RETURN);
    CHECK(chosen == std::vector<int>{4});
    CHECK_FALSE(ui::activePick());
    CHECK(GetFocus() == editor.hwnd());

    open();
    press(VK_ESCAPE);
    CHECK_FALSE(ui::activePick());
    CHECK(GetFocus() == editor.hwnd());

    open();
    type(L"zzz");
    CHECK(ui::activePick()->visible.empty());
    CHECK(ui::activePick()->selected == -1);
    press(VK_RETURN);
    CHECK(ui::activePick());
    open({.filter = [](const std::string& q) { return q.empty() ? std::vector<int>{3, 1} : std::vector<int>{1, 99}; }});  // 置き換え
    CHECK(ui::activePick()->visible == std::vector<std::string>{"README.md", "src/ui/widget.cpp"});
    type(L"a");
    CHECK(ui::activePick()->visible == std::vector<std::string>{"src/ui/widget.cpp"});
    editor.focus();  // 他へ移ったら閉じ、フォーカスは奪い返さない
    CHECK_FALSE(ui::activePick());
    pump();
    CHECK(GetFocus() == editor.hwnd());

    open();
    const HWND popup = GetAncestor(GetFocus(), GA_ROOT);
    const HWND list = FindWindowExW(popup, nullptr, L"CppEditorWidget", nullptr);
    HWND target = nullptr;  // 一覧は、EDIT を持たない方の子
    for (HWND h = list; h; h = FindWindowExW(popup, h, L"CppEditorWidget", nullptr)) {
        if (!FindWindowExW(h, nullptr, L"EDIT", nullptr)) target = h;
    }
    REQUIRE(target);
    const LPARAM third = MAKELPARAM(editor.px(60), editor.px(24 * 2 + 12));
    SendMessageW(target, WM_LBUTTONDOWN, MK_LBUTTON, third);
    SendMessageW(target, WM_LBUTTONUP, 0, third);
    CHECK(chosen == std::vector<int>{4, 2});
    CHECK(pumpUntil([&] { return !IsWindow(popup); }));

    // 選んだ後に、続けて次の選択を開ける
    ui::pick(editor.hwnd(), items, {}, [&](int) { open(); });
    press(VK_RETURN);
    CHECK(ui::activePick());
    ui::closePick();
    CHECK_FALSE(ui::activePick());
    CHECK(chosen.size() == 2);
}

TEST_CASE("吹き出し") {
    Host host(1000, 500);
    Probe editor(host.hwnd, {.focusable = true});
    editor.setBounds(host.area());
    editor.focus();
    const auto tip = [] {
        HWND found = nullptr;
        EnumThreadWindows(
            GetCurrentThreadId(),
            [](HWND h, LPARAM out) -> BOOL {
                wchar_t cls[64]{};
                GetClassNameW(h, cls, 64);
                if (std::wstring_view(cls) == L"CppEditorWidget" && IsWindowVisible(h)) *reinterpret_cast<HWND*>(out) = h;
                return TRUE;
            },
            reinterpret_cast<LPARAM>(&found));
        return found;
    };
    POINT p{editor.px(40), editor.px(200)};
    ClientToScreen(editor.hwnd(), &p);
    const std::string text = "void push_back(const std::string& value, int count)";
    ui::showTip(editor.hwnd(), p, text, {.above = true, .code = true, .strongStart = 15, .strongEnd = 39});
    CHECK(ui::activeTip() == text);
    CHECK(GetFocus() == editor.hwnd());
    pump();
    REQUIRE(tip());
    RECT rc{};
    GetWindowRect(tip(), &rc);
    CHECK(rc.bottom == p.y);
    shot(tip(), "tip_code");

    std::string longText = "とても長い説明です。";
    for (int i = 0; i < 5; ++i) longText += longText;
    MONITORINFO mi{sizeof mi, {}, {}, 0};
    GetMonitorInfoW(MonitorFromWindow(host.hwnd, MONITOR_DEFAULTTONEAREST), &mi);
    for (const POINT corner : {POINT{mi.rcWork.right - 5, mi.rcWork.bottom - 5}, POINT{mi.rcWork.left, mi.rcWork.top}}) {
        for (const bool above : {true, false}) {
            ui::showTip(editor.hwnd(), corner, longText, {.above = above});
            GetWindowRect(tip(), &rc);
            CHECK(rc.left >= mi.rcWork.left);
            CHECK(rc.top >= mi.rcWork.top);
            CHECK(rc.right <= mi.rcWork.right);
            CHECK(rc.bottom <= mi.rcWork.bottom);
            CHECK(rc.right - rc.left <= editor.px(640));
        }
    }
    ui::showTip(editor.hwnd(), p, longText);
    pump();
    shot(tip(), "tip_long");
    CHECK(SendMessageW(tip(), WM_MOUSEACTIVATE, 0, 0) == MA_NOACTIVATE);
    ui::hideTip();
    CHECK(ui::activeTip().empty());
    CHECK_FALSE(tip());
}
