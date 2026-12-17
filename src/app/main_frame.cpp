// ウィンドウの手続き、部品の配置と境目のドラッグ、キーを配る順
#include <windows.h>

#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "app/build_service.h"
#include "app/main_window.h"
#include "app/terminal_service.h"
#include "app/test_server.h"
#include "app/tree_drop.h"
#include "core/i18n.h"
#include "core/text.h"
#include "terminal/screen.h"

namespace app {

namespace fs = std::filesystem;
namespace theme = ui::theme;

namespace {

std::vector<fs::path> filterDropFiles(const std::vector<fs::path>& paths) {
    std::vector<fs::path> out;
    std::error_code ec;
    for (const auto& p : paths) {
        if (!p.empty() && !fs::is_directory(p, ec)) out.push_back(p);
    }
    return out;
}

}  // namespace

void MainWindow::createFrame() {
    WNDCLASSW wc{};
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));
    wc.hbrBackground = CreateSolidBrush(theme::editorBg.ref());
    wc.lpszClassName = L"CppEditorMain";
    RegisterClassW(&wc);

    POINT cursor{};
    GetCursorPos(&cursor);
    MONITORINFO mi{sizeof mi, {}, {}, 0};
    GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY), &mi);
    const RECT work = mi.rcWork;
    const int w = (work.right - work.left) * 85 / 100, h = (work.bottom - work.top) * 85 / 100;
    RECT r{work.left + (work.right - work.left - w) / 2, work.top + (work.bottom - work.top - h) / 2, 0, 0};
    r.right = r.left + w;
    r.bottom = r.top + h;
    const json::Value& last = state_["window"];
    if (last["w"].integer() > 200 && last["h"].integer() > 150) {
        const int x = last["x"].integer(), y = last["y"].integer();
        const RECT old{x, y, x + last["w"].integer(), y + last["h"].integer()}, bar{x, y, old.right, y + 40};
        if (MonitorFromRect(&bar, MONITOR_DEFAULTTONULL)) r = old;  // 外したモニタの上には出さない
    }
    CreateWindowExW(0, wc.lpszClassName, L"PrestoIDE", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, r.left, r.top, r.right - r.left, r.bottom - r.top, nullptr,
                    nullptr, wc.hInstance, this);
    if (!hwnd_) throw std::runtime_error(core::tr("ウィンドウを作れません"));
    ui::darkTitleBar(hwnd_);
}

json::Value MainWindow::placement() const {
    WINDOWPLACEMENT p{};
    p.length = sizeof p;
    GetWindowPlacement(hwnd_, &p);
    MONITORINFO mi{sizeof mi, {}, {}, 0};  // rcNormalPosition は作業領域からの座標
    GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi);
    const RECT& r = p.rcNormalPosition;
    auto o = json::Value::makeObject();
    o.set("x", static_cast<int>(r.left + mi.rcWork.left - mi.rcMonitor.left)).set("y", static_cast<int>(r.top + mi.rcWork.top - mi.rcMonitor.top));
    o.set("w", static_cast<int>(r.right - r.left)).set("h", static_cast<int>(r.bottom - r.top)).set("max", IsZoomed(hwnd_) != FALSE);
    return o;
}

int MainWindow::px(float dip) const { return static_cast<int>(std::lround(dip * static_cast<float>(GetDpiForWindow(hwnd_)) / 96)); }

LRESULT CALLBACK MainWindow::proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_NCCREATE) {
        auto* created = static_cast<MainWindow*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
        created->hwnd_ = h;
        SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(created));
    }
    auto* self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    if (!self) return DefWindowProcW(h, m, w, l);
    try {
        return self->handle(m, w, l);
    } catch (const std::exception& e) {
        OutputDebugStringA("MainWindow: ");
        OutputDebugStringA(e.what());
        OutputDebugStringA("\n");
        return 0;
    }
}

LRESULT MainWindow::handle(UINT m, WPARAM w, LPARAM l) {
    const POINT at{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
    switch (m) {
        case WM_SIZE:
            if (w != SIZE_MINIMIZED) layout();
            return 0;
        case WM_DPICHANGED: {
            const RECT& r = *reinterpret_cast<const RECT*>(l);
            SetWindowPos(hwnd_, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
            layout();
            return 0;
        }
        case WM_GETMINMAXINFO: reinterpret_cast<MINMAXINFO*>(l)->ptMinTrackSize = {px(400), px(260)}; return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            paintGrips(BeginPaint(hwnd_, &ps));
            EndPaint(hwnd_, &ps);
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_PRINTCLIENT: paintGrips(reinterpret_cast<HDC>(w)); return 0;
        case WM_SETCURSOR: {
            POINT p{};
            GetCursorPos(&p);
            ScreenToClient(hwnd_, &p);
            const Grip g = LOWORD(l) == HTCLIENT && reinterpret_cast<HWND>(w) == hwnd_ ? gripAt(p) : Grip::None;
            if (g == Grip::None) break;
            SetCursor(LoadCursorW(nullptr, g == Grip::Panel ? IDC_SIZENS : IDC_SIZEWE));
            return TRUE;
        }
        case WM_LBUTTONDOWN:
            drag_ = gripAt(at);
            if (drag_ != Grip::None) {
                dragStartSize_ = drag_ == Grip::Tree ? treeWidth_ : panelHeight_;
                SetCapture(hwnd_);
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return 0;
        case WM_MOUSEMOVE:
            if (drag_ != Grip::None) {
                // 配置が変わると Windows が今のカーソルの位置で WM_MOUSEMOVE を作る。
                // 左ボタンが押されていない移動はドラッグの動きではないので無視する
                if (!(w & MK_LBUTTON)) return 0;
                dragTo(at);
                // WM_PAINT は入力より後回しなので、待つと配置の計算ばかり続いて絵が付いてこない。
                // ここで描き終えれば、その間のマウスの動きは Windows が 1 つにまとめる
                RedrawWindow(hwnd_, nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN);
            } else {
                const Grip h = gripAt(at);
                if (h != hoverGrip_) {
                    hoverGrip_ = h;
                    if (h != Grip::None) {
                        TRACKMOUSEEVENT tme{sizeof tme, TME_LEAVE, hwnd_, 0};
                        TrackMouseEvent(&tme);
                    }
                    InvalidateRect(hwnd_, nullptr, FALSE);
                }
            }
            return 0;
        case WM_MOUSELEAVE:
            if (hoverGrip_ != Grip::None) {
                hoverGrip_ = Grip::None;
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return 0;
        case WM_LBUTTONUP:
            if (drag_ != Grip::None) {
                drag_ = Grip::None;
                if (GetCapture() == hwnd_) ReleaseCapture();
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return 0;
        case WM_CAPTURECHANGED:
            if (drag_ != Grip::None) {
                drag_ = Grip::None;
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return 0;
        case WM_SYSCOMMAND:
            if ((w & 0xFFF0) == SC_KEYMENU && l != L' ') return 0;  // Alt の単押しや Alt+英字でメニューに入らない
            break;
        case WM_ACTIVATE: {
            const bool active = LOWORD(w) != WA_INACTIVE;
            if (!active && editor_ && editor_->draggingTab()) editor_->cancelTabDrag();
            if (const HWND f = GetFocus(); !active && f && IsChild(hwnd_, f)) lastFocus_ = f;
            DWORD other = 0;
            if (l) GetWindowThreadProcessId(reinterpret_cast<HWND>(l), &other);
            // 自分の確認のウィンドウや候補のウィンドウとの行き来は数えない
            if (other != GetCurrentProcessId() && !quitting_ && startupMs_ >= 0) {
                if (active) editor_->checkDisk({});
                windowActivated(active);
            }
            if (!active) return 0;
            break;  // 既定の処理が WM_SETFOCUS を送る
        }
        case WM_SETFOCUS:
            if (quitting_ || !editor_) return 0;
            if (lastFocus_ && IsWindow(lastFocus_) && IsWindowVisible(lastFocus_)) SetFocus(lastFocus_);
            else if (!welcome_) focusEditor();
            return 0;
        case WM_COPYDATA: return test_ && !quitting_ && test_->receive(*reinterpret_cast<const COPYDATASTRUCT*>(l)) ? 1 : 0;
        case WM_TIMER:
            if (w == kSaveTimer) saveAll(false);
            return 0;
        case WM_CLOSE:
            if (!quitting_ && readyToQuit()) quit();
            return 0;
        case WM_ENDSESSION:  // ログオフ。聞く時間はないので、状態だけ残す
            if (w && !quitting_) saveAll(true);
            return 0;
        case WM_DESTROY: PostQuitMessage(0); return 0;
        default: break;
    }
    return DefWindowProcW(hwnd_, m, w, l);
}

void MainWindow::initDropTarget() {
    if (dropTarget_) return;
    // 起動時は CoInitializeEx だけにしてあり、ここで OLE にする (同じ STA なので重ねて呼べる)
    oleInitialized_ = SUCCEEDED(OleInitialize(nullptr));
    if (!oleInitialized_) return;
    FileDropTarget::Host host;
    host.hwnd = hwnd_;
    host.classify = [this](POINT screen) { return dropZoneAt(screen); };
    host.dragOverTree = [this](POINT screen, const std::vector<fs::path>& paths, bool fromTree, DWORD keyState, DWORD allowed) -> DWORD {
        POINT client = screen;
        ScreenToClient(tree_->list().hwnd(), &client);
        const auto dir = tree_->dropDirAt(client);
        const TreeDropKind kind = dir ? decideTreeDrop(paths, *dir, fromTree, (keyState & MK_CONTROL) != 0) : TreeDropKind::None;
        DWORD effect = DROPEFFECT_NONE;
        if (kind == TreeDropKind::Move && (allowed & DROPEFFECT_MOVE) != 0) effect = DROPEFFECT_MOVE;
        else if (kind == TreeDropKind::Copy && (allowed & DROPEFFECT_COPY) != 0) effect = DROPEFFECT_COPY;
        tree_->updateDropHighlight(client, effect != DROPEFFECT_NONE);
        return effect;
    };
    host.dragLeaveTree = [this] { tree_->clearDropHighlight(); };
    host.dropTree = [this](POINT screen, std::vector<fs::path> paths, bool fromTree, DWORD keyState) {
        POINT client = screen;
        ScreenToClient(tree_->list().hwnd(), &client);
        const auto dir = tree_->dropDirAt(client);
        if (!dir) return;
        const TreeDropKind kind = decideTreeDrop(paths, *dir, fromTree, (keyState & MK_CONTROL) != 0);
        if (kind == TreeDropKind::None) return;
        const bool move = kind == TreeDropKind::Move;
        // 落とした側 (エクスプローラー) を待たせないよう、ファイル操作は後で回す
        post()([this, list = std::move(paths), targetDir = *dir, move] {
            if (!quitting_) tree_->dropFiles(list, targetDir, move);
        });
    };
    host.dragOverEditor = [this](POINT screen, const std::vector<fs::path>& paths, DWORD allowed) -> DWORD {
        if ((allowed & DROPEFFECT_COPY) == 0 || filterDropFiles(paths).empty()) {
            editor_->fileDragLeave();
            return DROPEFFECT_NONE;
        }
        return editor_->fileDragOver(screen) ? DROPEFFECT_COPY : DROPEFFECT_NONE;
    };
    host.dragLeaveEditor = [this] { editor_->fileDragLeave(); };
    host.dropEditor = [this](POINT screen, std::vector<fs::path> paths) {
        auto files = filterDropFiles(paths);
        if (files.empty()) return;
        // 落とした側 (エクスプローラー) を待たせないよう、ファイルを開く処理は後で回す
        post()([this, list = std::move(files), screen] {
            if (!quitting_) editor_->fileDrop(list, screen);
        });
    };
    host.dragOverTerminal = [this](const std::vector<fs::path>& paths, DWORD allowed) -> DWORD {
        if (paths.empty() || !canDropTerminal()) return DROPEFFECT_NONE;
        if ((allowed & DROPEFFECT_LINK) != 0) return DROPEFFECT_LINK;
        if ((allowed & DROPEFFECT_COPY) != 0) return DROPEFFECT_COPY;
        return DROPEFFECT_NONE;
    };
    host.dropTerminal = [this](std::vector<fs::path> paths) {
        if (paths.empty() || !canDropTerminal()) return;
        post()([this, list = std::move(paths)] {
            if (!quitting_) dropTerminal(list);
        });
    };
    host.dropOther = [this](std::vector<fs::path> paths) {
        // 落とした側 (エクスプローラー) を待たせないよう、確認のウィンドウなどは後で出す
        post()([this, list = std::move(paths)] {
            if (!quitting_) dropOther(list);
        });
    };
    dropTarget_.Attach(new FileDropTarget(std::move(host)));
    RegisterDragDrop(hwnd_, dropTarget_.Get());
}

void MainWindow::revokeDropTarget() {
    if (dropTarget_) {
        dropTarget_->detach();
        if (hwnd_ && IsWindow(hwnd_)) RevokeDragDrop(hwnd_);
        dropTarget_.Reset();
    }
    if (std::exchange(oleInitialized_, false)) OleUninitialize();
}

DropZone MainWindow::dropZoneAt(POINT screen) const {
    const HWND treeHwnd = tree_ ? tree_->list().hwnd() : nullptr;
    const HWND editorHwnd = editor_ ? editor_->hwnd() : nullptr;
    const HWND panelHwnd = panel_ ? panel_->hwnd() : nullptr;
    for (HWND h = WindowFromPoint(screen); h; h = GetAncestor(h, GA_PARENT)) {
        if (treeHwnd && h == treeHwnd) return DropZone::Tree;
        if (editorHwnd && h == editorHwnd) return DropZone::Editor;
        if (panelHwnd && h == panelHwnd) {
            const std::string cur = activePanel();
            if (cur == "terminal" || cur == "run") return DropZone::Terminal;
            return DropZone::Other;
        }
        if (h == hwnd_) break;
    }
    return DropZone::Other;
}

bool MainWindow::canDropTerminal() const {
    const std::string cur = activePanel();
    if (cur == "terminal") return terminal && terminal->activeRunning();
    if (cur == "run") return build && build->runRunning();
    return false;
}

bool MainWindow::dropTerminal(const std::vector<fs::path>& paths) {
    if (paths.empty()) return false;
    std::vector<std::string> utf8;
    utf8.reserve(paths.size());
    for (const auto& p : paths) {
        const std::string s = core::pathUtf8(p);
        if (!s.empty()) utf8.push_back(s);
    }
    const std::string text = terminal::formatDropPaths(utf8);
    if (text.empty()) return false;
    const std::string cur = activePanel();
    if (cur == "terminal") return terminal && terminal->pasteActive(text);
    if (cur == "run") return build && build->pasteToRun(text);
    return false;
}

void MainWindow::dropOther(const std::vector<fs::path>& paths) {
    std::error_code ec;
    for (const auto& p : paths) {
        if (fs::is_directory(p, ec) || target_.root.empty()) return relaunch(p);
        editor_->open(p);
    }
}

// ---- 配置 ----

void MainWindow::layout() {
    if (!status_) return;  // まだ作っている途中
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    const int w = rc.right, top = px(theme::toolbarHeight), bottom = std::max<int>(rc.bottom - px(theme::statusHeight), top), gap = px(theme::splitter);
    treeGrip_ = panelGrip_ = {};
    toolbar_->setBounds({0, 0, w, top});
    status_->setBounds({0, bottom, w, rc.bottom});
    const bool work = !welcome_;
    const int barW = work ? px(theme::activityWidth) : 0;
    const bool leftOpen = work && leftOpen_ && !left_->current().empty() && !maximized_;
    const bool panel = work && panelOpen_ && !maximized_;
    const bool panelMax = panel && panelMaximized_;
    if (work) bar_->setBounds({0, top, barW, bottom});
    int left = barW;
    if (leftOpen) {
        const int width = std::clamp(px(treeWidth_), px(100), std::max((w - barW) * 4 / 10, px(100)));
        left_->setBounds({barW, top, barW + width, bottom});
        treeGrip_ = {barW + width, top, barW + width + gap, bottom};
        left = barW + width + gap;
    } else if (work && !maximized_) {
        treeGrip_ = {barW, top, barW + gap, bottom};
        left = barW + gap;
    }
    int middle = bottom;
    if (panelMax) {
        panel_->setBounds({left, top, w, bottom});
        middle = top;
    } else if (panel) {
        const int space = bottom - top, height = std::clamp(px(panelHeight_), std::min(px(90), space / 2), std::max(space * 7 / 10, 1));
        panel_->setBounds({left, bottom - height, w, bottom});
        middle = bottom - height - gap;
        panelGrip_ = {left, middle, w, middle + gap};
    } else if (work && !maximized_) {
        middle = std::max(bottom - gap, top);
        panelGrip_ = {left, middle, w, bottom};
    }
    if (work && !panelMax) editor_->setBounds({left, top, w, middle});
    else if (!work) welcome_->setBounds({0, top, w, bottom});
    const auto show = [](ui::Widget& x, bool on) {
        if (x.visible() != on) x.show(on);
    };
    show(*bar_, work);
    show(*left_, leftOpen);
    show(*panel_, panel);
    show(*editor_, work && !panelMax);
    syncBar();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::paintGrips(HDC dc) {
    const auto fill = [&](const RECT& r, ui::Color c) {
        if (r.right <= r.left || r.bottom <= r.top) return;
        SetDCBrushColor(dc, c.ref());
        FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    };
    const int one = std::max(px(1), 1);
    const int accentW = std::max(px(2), 2);
    const bool treeHot = drag_ == Grip::Tree || hoverGrip_ == Grip::Tree;
    const bool panelHot = drag_ == Grip::Panel || hoverGrip_ == Grip::Panel;
    if (treeGrip_.right > treeGrip_.left) {
        fill(treeGrip_, leftOpen_ ? theme::panelBg : theme::editorBg);
        if (treeHot) {
            const int cx = (treeGrip_.left + treeGrip_.right) / 2;
            fill({cx - accentW / 2, treeGrip_.top, cx - accentW / 2 + accentW, treeGrip_.bottom}, theme::accent);
        } else if (leftOpen_) {
            fill({treeGrip_.right - one, treeGrip_.top, treeGrip_.right, treeGrip_.bottom}, theme::border);
        } else {
            fill({treeGrip_.left, treeGrip_.top, treeGrip_.left + one, treeGrip_.bottom}, theme::border);
        }
    }
    if (panelGrip_.bottom > panelGrip_.top) {
        fill(panelGrip_, panelOpen_ ? theme::panelBg : theme::editorBg);
        if (panelHot) {
            const int cy = (panelGrip_.top + panelGrip_.bottom) / 2;
            fill({panelGrip_.left, cy - accentW / 2, panelGrip_.right, cy - accentW / 2 + accentW}, theme::accent);
        } else if (panelOpen_) {
            fill({panelGrip_.left, panelGrip_.top, panelGrip_.right, panelGrip_.top + one}, theme::border);
        } else {
            fill({panelGrip_.left, panelGrip_.bottom - one, panelGrip_.right, panelGrip_.bottom}, theme::border);
        }
        // パネルの上の境界の中央に「⋯」の目印を描く
        const int dot = std::max(px(2), 2), step = std::max(px(5), 4);
        const int cx = (panelGrip_.left + panelGrip_.right) / 2;
        const int cy = (panelGrip_.top + panelGrip_.bottom) / 2;
        const ui::Color dotColor = panelHot ? theme::accent : theme::textDim;
        if (panelGrip_.right - panelGrip_.left > step * 4) {
            for (const int dx : {-step, 0, step})
                fill({cx + dx - dot / 2, cy - dot / 2, cx + dx - dot / 2 + dot, cy - dot / 2 + dot}, dotColor);
        }
    }
}

MainWindow::Grip MainWindow::gripAt(POINT p) const {
    const int pad = px(3);
    const auto nearRect = [&](const RECT& r, int dx, int dy) {
        if (r.right <= r.left || r.bottom <= r.top) return false;
        const RECT expanded{r.left - dx, r.top - dy, r.right + dx, r.bottom + dy};
        return PtInRect(&expanded, p) != FALSE;
    };
    if (nearRect(treeGrip_, pad, 0)) return Grip::Tree;
    if (nearRect(panelGrip_, 0, pad)) return Grip::Panel;
    return Grip::None;
}

void MainWindow::dragTo(POINT p) {
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    const auto dip = [&](int v) { return static_cast<float>(v) * 96 / static_cast<float>(GetDpiForWindow(hwnd_)); };
    if (drag_ == Grip::Tree) {
        const float raw = dip(p.x) - theme::activityWidth;
        if (raw < 50.0f) {
            if (leftOpen_) {
                leftOpen_ = false;
                treeWidth_ = dragStartSize_;
                layout();
            }
            return;
        }
        if (!leftOpen_) {
            leftOpen_ = true;
            maximized_ = false;
            if (left_->current().empty() && left_->has("files")) left_->select("files", false);
        }
        treeWidth_ = std::max(raw, 100.0f);
        layout();
        return;
    }
    if (drag_ == Grip::Panel) {
        const float raw = dip(rc.bottom - p.y) - theme::statusHeight;
        if (raw < 45.0f) {
            if (panelOpen_) {
                panelOpen_ = false;
                panelMaximized_ = false;
                panelHeight_ = dragStartSize_;
                layout();
            }
            return;
        }
        if (!panelOpen_) {
            panelOpen_ = true;
            maximized_ = false;
            const std::string id = !panel_->current().empty() && panel_->has(panel_->current()) ? panel_->current() : "problems";
            panel_->select(id, false);
        }
        panelHeight_ = std::max(raw, 90.0f);
        layout();
    }
}

// ---- キー ----

std::string MainWindow::focusName() const {
    if (ui::activeDialog()) return "dialog";
    const HWND f = GetFocus();
    if (!f) return "other";
    if (ui::activePick() && !IsChild(hwnd_, f)) return "pick";
    if (editor_->findFocused()) return "find";
    if (f == editor_->sciHwnd()) return "editor";
    if (tree_->list().focused()) return "tree";
    if (left_->focused()) return "panel";
    if (editor_->toolTabFocused()) return "side";
    if (panel_->focused()) return panel_->current() == "terminal" || panel_->current() == "run" ? "terminal" : "panel";
    return "other";
}

Focus MainWindow::focusPlace() const {
    const std::string f = focusName();
    return f == "editor" ? Focus::Editor : f == "terminal" ? Focus::Terminal : f == "side" ? Focus::Side : Focus::Other;
}

const Command* MainWindow::matchKey(const MSG& m) {
    consumed_ = false;
    if ((m.message != WM_KEYDOWN && m.message != WM_SYSKEYDOWN) || m.wParam == VK_PROCESSKEY || ui::activeDialog()) return nullptr;
    if (m.wParam == VK_ESCAPE && editor_ && editor_->draggingTab()) {
        editor_->cancelTabDrag();
        consumed_ = true;
        return nullptr;
    }
    const ui::KeyChord k{static_cast<UINT>(m.wParam), GetKeyState(VK_CONTROL) < 0, GetKeyState(VK_SHIFT) < 0, GetKeyState(VK_MENU) < 0};
    if (m.hwnd == editor_->sciHwnd() && editor_->keyFilter && editor_->keyFilter(k)) {
        consumed_ = true;
        return nullptr;
    }
    return commands_.match(k, focusPlace());
}

bool MainWindow::handleKey(const ui::KeyChord& chord) {
    if (chord.vk == VK_PROCESSKEY || ui::activeDialog()) return false;
    const Command* c = commands_.match(chord, focusPlace());
    if (!c) return false;
    post()([this, id = std::string(c->id)] { commands_.run(id); });
    return true;
}

// Shift を 2 回 (間に他のキーやクリックがなく、400ms 以内)
void MainWindow::noteShift(const MSG& m) {
    const bool down = m.message == WM_KEYDOWN || m.message == WM_SYSKEYDOWN, up = m.message == WM_KEYUP || m.message == WM_SYSKEYUP;
    const bool press = m.message == WM_LBUTTONDOWN || m.message == WM_RBUTTONDOWN || m.message == WM_MOUSEWHEEL;
    if (press || (down && m.wParam != VK_SHIFT)) {
        shiftAlone_ = false;
        shiftUpAt_ = 0;
    } else if (down) {
        if (!(m.lParam & (1 << 30))) shiftAlone_ = GetKeyState(VK_CONTROL) >= 0 && GetKeyState(VK_MENU) >= 0;
    } else if (up && m.wParam == VK_SHIFT && std::exchange(shiftAlone_, false)) {
        const ULONGLONG now = GetTickCount64();
        if (now - std::exchange(shiftUpAt_, now) >= 400 || ui::activeDialog()) return;
        shiftUpAt_ = 0;
        commands_.run("go.file");
    }
}

void MainWindow::process(const MSG& m) {
    try {
        noteShift(m);
        if (const Command* c = matchKey(m)) {
            commands_.run(std::string(c->id));
            return;
        }
        if (consumed_) return;
    } catch (const std::exception& e) {
        OutputDebugStringA(e.what());
        return;
    }
    TranslateMessage(&m);
    DispatchMessageW(&m);
}

void MainWindow::nextArea() {
    const std::string f = focusName();
    const bool inLeft = left_->visible() && left_->focused();
    const bool inSide = editor_->toolTabFocused();
    const bool hasSide = !editor_->activeToolTab().empty();
    if (f == "editor" && hasSide) editor_->focusActiveToolTab();
    else if ((f == "editor" || inSide) && panel_->visible()) panel_->focusCurrent();
    else if (!inLeft && left_->visible()) left_->focusCurrent();
    else focusEditor();
}

}  // namespace app
