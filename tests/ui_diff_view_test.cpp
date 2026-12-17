// 差分ビュー (line_align と DiffView) のテスト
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

#include "editor/file_text.cpp"
#include "editor/line_align.cpp"
#include "editor/sci.cpp"
#include "editor/diff_view.cpp"

#include <functional>
#include <optional>
#include <string>
#include <vector>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "uxtheme.lib")
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='amd64' publicKeyToken='6595b64144ccf1df' language='*'\"")

using editor::DiffHunk;
using editor::DiffOptions;
using editor::DiffView;
using editor::alignLines;

namespace {

void pump() {
    MSG m;
    while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
}

bool pumpUntil(const std::function<bool()>& done, int ms = 5000) {
    const auto end = GetTickCount64() + static_cast<ULONGLONG>(ms);
    while (!done()) {
        if (GetTickCount64() > end) return false;
        pump();
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
    }
    return true;
}

constexpr UINT kPostMsg = WM_APP + 101;

struct Host {
    HWND hwnd = nullptr;
    std::mutex postMu;
    std::deque<core::Task> postQueue;

    explicit Host(int w = 820, int h = 500) {
        static const bool ready = [] {
            SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
            ui::initDarkMode();
            WNDCLASSW wc{};
            wc.lpfnWndProc = wndProc;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.lpszClassName = L"UiDiffViewTest";
            return RegisterClassW(&wc) != 0;
        }();
        REQUIRE(ready);
        hwnd = CreateWindowExW(0, L"UiDiffViewTest", L"差分ビューの確認", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, 80, 80, w, h, nullptr,
                               nullptr, GetModuleHandleW(nullptr), this);
        REQUIRE(hwnd != nullptr);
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

    core::Post poster() {
        return [this](core::Task t) {
            {
                std::lock_guard lock(postMu);
                postQueue.push_back(std::move(t));
            }
            PostMessageW(hwnd, kPostMsg, 0, 0);
        };
    }

    static LRESULT CALLBACK wndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
        if (m == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(l);
            SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            return TRUE;
        }
        auto* self = reinterpret_cast<Host*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (m == kPostMsg && self) {
            while (true) {
                core::Task t;
                {
                    std::lock_guard lock(self->postMu);
                    if (self->postQueue.empty()) break;
                    t = std::move(self->postQueue.front());
                    self->postQueue.pop_front();
                }
                if (t) t();
            }
            return 0;
        }
        return DefWindowProcW(h, m, w, l);
    }
};

}  // namespace

TEST_CASE("alignLines: 同一・空・改行コード混在") {
    {
        const auto r = alignLines("", "");
        CHECK(r.hunks.empty());
        CHECK(r.leftLines == 0);
        CHECK(r.rightLines == 0);
        CHECK_FALSE(r.fallback);
    }
    {
        const auto r = alignLines("a\nb\nc\n", "a\r\nb\r\nc\r\n");
        CHECK(r.hunks.empty());
        CHECK(r.leftLines == 3);
        CHECK(r.rightLines == 3);
        CHECK_FALSE(r.fallback);
    }
    {
        const auto r = alignLines("a\nb", "a\r\nb\n");
        CHECK(r.hunks.empty());
    }
}

TEST_CASE("alignLines: 追加だけ・削除だけ・変更") {
    // 追加だけ (中間)
    {
        const auto r = alignLines("a\nc\n", "a\nb1\nb2\nc\n");
        REQUIRE(r.hunks.size() == 1);
        CHECK(r.hunks[0] == DiffHunk{1, 0, 1, 2});
    }
    // 削除だけ (中間)
    {
        const auto r = alignLines("a\nb1\nb2\nc\n", "a\nc\n");
        REQUIRE(r.hunks.size() == 1);
        CHECK(r.hunks[0] == DiffHunk{1, 2, 1, 0});
    }
    // 変更 (行数同じ)
    {
        const auto r = alignLines("a\nb\nc\n", "a\nB\nc\n");
        REQUIRE(r.hunks.size() == 1);
        CHECK(r.hunks[0] == DiffHunk{1, 1, 1, 1});
    }
    // 変更 (行数異なる)
    {
        const auto r = alignLines("a\nb\nc\n", "a\nB1\nB2\nc\n");
        REQUIRE(r.hunks.size() == 1);
        CHECK(r.hunks[0] == DiffHunk{1, 1, 1, 2});
    }
}

TEST_CASE("alignLines: 先頭・末尾・片側が空・複数 hunk") {
    // 先頭に追加
    {
        const auto r = alignLines("b\nc\n", "a\nb\nc\n");
        REQUIRE(r.hunks.size() == 1);
        CHECK(r.hunks[0] == DiffHunk{0, 0, 0, 1});
    }
    // 末尾を削除
    {
        const auto r = alignLines("a\nb\nc\n", "a\nb\n");
        REQUIRE(r.hunks.size() == 1);
        CHECK(r.hunks[0] == DiffHunk{2, 1, 2, 0});
    }
    // 左が空
    {
        const auto r = alignLines("", "x\ny\n");
        REQUIRE(r.hunks.size() == 1);
        CHECK(r.hunks[0] == DiffHunk{0, 0, 0, 2});
    }
    // 右が空
    {
        const auto r = alignLines("x\ny\n", "");
        REQUIRE(r.hunks.size() == 1);
        CHECK(r.hunks[0] == DiffHunk{0, 2, 0, 0});
    }
    // 複数の hunk
    {
        const auto r = alignLines("1\n2\n3\n4\n5\n6\n", "1\nTWO\n3\n4\n4.5\n5\n");
        REQUIRE(r.hunks.size() == 3);
        CHECK(r.hunks[0] == DiffHunk{1, 1, 1, 1});
        CHECK(r.hunks[1] == DiffHunk{4, 0, 4, 1});
        CHECK(r.hunks[2] == DiffHunk{5, 1, 6, 0});
    }
}

TEST_CASE("alignLines: 行数上限・計算量上限を超えると全体を 1 つの変更にする") {
    // 2 万行超え (差分あり)
    {
        std::string a, b;
        a.reserve(21000 * 6);
        b.reserve(21000 * 6);
        for (int i = 0; i < 20005; ++i) {
            a += "line\n";
            b += (i == 10000) ? "DIFF\n" : "line\n";
        }
        const auto r = alignLines(a, b);
        CHECK(r.fallback);
        REQUIRE(r.hunks.size() == 1);
        CHECK(r.hunks[0] == DiffHunk{0, 20005, 0, 20005});
    }
    // 計算量上限超え (編集距離 > kMaxAlignEditDistance)
    {
        std::string a, b;
        for (int i = 0; i < 1500; ++i) {
            a += "old_" + std::to_string(i) + "\n";
            b += "new_" + std::to_string(i) + "\n";
        }
        const auto r = alignLines(a, b);
        CHECK(r.fallback);
        REQUIRE(r.hunks.size() == 1);
        CHECK(r.hunks[0] == DiffHunk{0, 1500, 0, 1500});
    }
}

TEST_CASE("DiffView: 件数・移動・accept/reject・rightText") {
    Host host;
    DiffOptions opt;
    opt.leftTitle = "before.cpp";
    opt.rightTitle = "after.cpp";
    opt.leftText = "int a = 1;\nint b = 2;\nint c = 3;\nint d = 4;\n";
    opt.rightText = "int a = 10;\nint b = 2;\nint c = 3;\nint d = 40;\nint e = 50;\n";
    opt.editableRight = true;
    opt.showDecisionButtons = true;
    opt.filePath = "sample.cpp";

    auto view = DiffView::create(host.hwnd, host.poster(), opt);
    REQUIRE(view != nullptr);
    view->setBounds(host.area());
    pump();

    CHECK(view->changeCount() == 2);
    CHECK(view->rightText() == opt.rightText);

    const auto s0 = view->testState();
    CHECK(s0["changeCount"].integer() == 2);
    CHECK(s0["currentChange"].integer() == -1);
    CHECK(s0["leftLines"].integer() == 4);
    CHECK(s0["rightLines"].integer() == 5);
    CHECK(s0["editableRight"].truthy());
    CHECK(s0["showDecisionButtons"].truthy());

    // 次・前の移動と折り返し
    view->goChange(1);
    CHECK(view->testState()["currentChange"].integer() == 0);
    view->press("next");
    CHECK(view->testState()["currentChange"].integer() == 1);
    view->press("next");
    CHECK(view->testState()["currentChange"].integer() == 0);
    view->press("prev");
    CHECK(view->testState()["currentChange"].integer() == 1);

    // 承諾・拒否ボタン
    std::vector<bool> decisions;
    view->onDecision = [&](bool accepted) { decisions.push_back(accepted); };
    view->press("accept");
    view->press("reject");
    REQUIRE(decisions.size() == 2);
    CHECK(decisions[0] == true);
    CHECK(decisions[1] == false);

    // setTexts で差し替え
    view->setTexts("same\nline\n", "same\nline\n");
    pump();
    CHECK(view->changeCount() == 0);
    CHECK(view->testState()["currentChange"].integer() == -1);
}

TEST_CASE("DiffView: 比較専用モード (ボタンなし・読み取り専用) と非同期計算") {
    Host host;
    DiffOptions opt;
    opt.leftTitle = "HEAD";
    opt.rightTitle = "Working Tree";
    opt.editableRight = false;
    opt.showDecisionButtons = false;
    opt.filePath = "large.cpp";

    // kAsyncThresholdBytes (32KB) を超えるテキストで裏スレッド計算を通す
    for (int i = 0; i < 1500; ++i) {
        const std::string line = "int value_" + std::to_string(i) + " = " + std::to_string(i) + ";\n";
        opt.leftText += line;
        if (i == 500) opt.rightText += "int value_500 = 99999;\n";
        else if (i == 1000) {
            opt.rightText += line;
            opt.rightText += "int extra = 1;\n";
        } else {
            opt.rightText += line;
        }
    }

    auto view = DiffView::create(host.hwnd, host.poster(), opt);
    REQUIRE(view != nullptr);
    view->setBounds(host.area());

    REQUIRE(pumpUntil([&] { return !view->testState()["computing"].truthy(); }));
    CHECK(view->changeCount() == 2);
    CHECK_FALSE(view->testState()["showDecisionButtons"].truthy());
    CHECK_FALSE(view->testState()["editableRight"].truthy());

    // ボタンなしのときは press("accept") で onDecision は呼ばれない
    bool called = false;
    view->onDecision = [&](bool) { called = true; };
    view->press("accept");
    CHECK_FALSE(called);
}
