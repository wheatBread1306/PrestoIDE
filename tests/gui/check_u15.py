"""U15: 底面パネルと左パネルの VS Code 風操作（開閉入口、状態バー件数、最大化、境界ドラッグ）。
python tests/gui/check_u15.py --dir build-dev
"""
import ctypes
import time

from guilib import App, Checker, make_project, setup, user32

WM_MOUSEMOVE = 0x0200
WM_LBUTTONDOWN = 0x0201
WM_LBUTTONUP = 0x0202
MK_LBUTTON = 0x0001


def lparam_xy(x, y):
    return ((int(y) & 0xFFFF) << 16) | (int(x) & 0xFFFF)


def post_click(hwnd, x, y):
    lp = lparam_xy(x, y)
    user32.PostMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, lp)
    user32.PostMessageW(hwnd, WM_LBUTTONUP, 0, lp)


def post_drag_start(hwnd, x, y):
    user32.PostMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, lparam_xy(x, y))


def post_drag_move(hwnd, x, y):
    user32.PostMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, lparam_xy(x, y))


def post_drag_end(hwnd, x, y):
    user32.PostMessageW(hwnd, WM_LBUTTONUP, 0, lparam_xy(x, y))


exe, work = setup("u15")
c = Checker()
proj = make_project(work / "proj")
main, header = proj / "src/main.cpp", proj / "src/shape.h"


def find_toolbar_btn(state, cmd):
    for item in state["toolbar"]:
        if item["command"] == cmd:
            return item
    return None


def test_menu_and_toolbar(app):
    app.open(main, 0, 0)
    app.wait("編集画面", lambda s: s["active"] and s, 5)

    # ≡ メニューに panel.toggle / panel.maximize があり、未分類コマンドがない
    m = app.ask("menu")
    c.ok("未分類コマンドがない", not m["unclassified"], m["unclassified"])
    submenus = {i["text"]: i.get("children", []) for i in m["items"] if i.get("children")}
    view_ids = [ch["id"] for ch in submenus.get("表示", [])]
    c.ok("表示メニューに panel.toggle と panel.maximize がある",
         "panel.toggle" in view_ids and "panel.maximize" in view_ids, view_ids)

    # ツールバー右端の配置ボタン
    s = app.state()
    btn_left = find_toolbar_btn(s, "view.toggleTree")
    btn_panel = find_toolbar_btn(s, "panel.toggle")
    c.ok("ツールバーに左パネル・底面パネルの切り替えボタンがある",
         btn_left is not None and btn_panel is not None, [i["command"] for i in s["toolbar"]])
    c.ok("初期状態は左パネル開・底面パネル閉",
         btn_left["active"] and not btn_panel["active"], (btn_left, btn_panel))

    # パネルの切り替え: 初回は「問題」で開く
    app.ask("toolbar", id="panel.toggle")
    s = app.wait("初回は問題タブで開く", lambda s: s["panel"] == "problems" and s, 5)
    c.ok("パネルの切り替え初回は問題", s["panel"] == "problems" and find_toolbar_btn(s, "panel.toggle")["active"])

    # 別タブへ切り替えてから閉じて開き直す → 前回のタブに復帰
    app.command("panel.cmake")
    app.wait("CMake タブへ切り替え", lambda s: s["panel"] == "cmake", 5)
    app.shot("panel_tabs")

    app.ask("toolbar", id="panel.toggle")
    s = app.wait("パネルを閉じる", lambda s: s["panel"] == "" and s, 5)
    c.ok("パネルの切り替えで閉じる", s["panel"] == "" and not find_toolbar_btn(s, "panel.toggle")["active"])

    app.key("Ctrl+J")
    s = app.wait("Ctrl+J で前回のタブに復帰", lambda s: s["panel"] == "cmake" and s, 5)
    c.ok("前回のタブ (cmake) で開き直す", s["panel"] == "cmake" and find_toolbar_btn(s, "panel.toggle")["active"])

    # 左パネルの切り替えボタン
    app.ask("toolbar", id="view.toggleTree")
    s = app.wait("左パネルを閉じる", lambda s: s["left"] == "" and s, 5)
    c.ok("左パネルボタンで閉じる", s["left"] == "" and not find_toolbar_btn(s, "view.toggleTree")["active"])
    app.ask("toolbar", id="view.toggleTree")
    s = app.wait("左パネルを開き直す", lambda s: s["left"] == "files" and s, 5)
    c.ok("左パネルボタンで開き直す", s["left"] == "files" and find_toolbar_btn(s, "view.toggleTree")["active"])


def test_status_bar_problems(app):
    app.command("panel.hide")
    app.wait("パネルを閉じる", lambda s: s["panel"] == "", 5)
    s = app.state()
    status_hwnd = s["rects"]["status"]["hwnd"]
    px = s["status"]["problemsX"]
    py = s["status"]["problemsY"]
    c.ok("状態バーに問題件数の領域がある", status_hwnd > 0 and px > 0 and py > 0, s["status"])

    post_click(status_hwnd, px, py)
    s = app.wait("状態バーの件数クリックで問題パネルが開く", lambda s: s["panel"] == "problems" and s, 5)
    c.ok("状態バーの件数クリックで問題パネル", s["panel"] == "problems")


def test_panel_maximize(app):
    app.command("panel.maximize")
    s = app.wait("パネル最大化", lambda s: s["panelMaximized"] and s, 5)
    c.ok("パネル最大化でエディターが隠れてパネルが広がる",
         s["panelMaximized"] and not s["rects"]["editor"]["visible"] and s["rects"]["panel"]["visible"]
         and s["rects"]["panel"]["y"] == s["rects"]["toolbar"]["y"] + s["rects"]["toolbar"]["h"],
         s["rects"])
    app.shot("panel_maximized")

    # もう一度で元に戻る
    app.command("panel.maximize")
    s = app.wait("パネル元に戻す", lambda s: not s["panelMaximized"] and s, 5)
    c.ok("もう一度でエディターが戻る", not s["panelMaximized"] and s["rects"]["editor"]["visible"])

    # 最大化中に別ファイルを開くと自動で元に戻る
    app.command("panel.maximize")
    app.wait("再最大化", lambda s: s["panelMaximized"], 5)
    app.open(header, 0, 0)
    s = app.wait("ファイルを開いて元に戻る", lambda s: not s["panelMaximized"] and s["rects"]["editor"]["visible"] and s, 5)
    c.ok("エディターが前面に来たら最大化が解除される", not s["panelMaximized"] and s["rects"]["editor"]["visible"])


def test_grip_drag(app):
    # 底面パネル: 閉じた帯からドラッグで開く → 小さくドラッグして閉じる → 前の大きさで開き直す
    app.command("panel.hide")
    s = app.wait("底面パネルを閉じる", lambda s: s["panel"] == "" and s, 5)
    pg = s["rects"]["panelGrip"]
    c.ok("閉じた底面パネルのつかむ帯が残る", pg["h"] > 0 and pg["w"] > 0, pg)

    gx = pg["x"] + pg["w"] // 2
    gy = pg["y"] + pg["h"] // 2
    post_drag_start(app.hwnd, gx, gy)
    post_drag_move(app.hwnd, gx, gy - 220)
    s = app.wait("底面ドラッグで開く", lambda s: s["panel"] != "" and s["rects"]["panel"]["visible"] and s["rects"]["panel"]["h"] >= 180 and s, 5)
    c.ok("閉じた底面の帯をドラッグして開く", s["panel"] == "problems" and s["rects"]["panel"]["h"] >= 180, s["rects"]["panel"])
    post_drag_end(app.hwnd, gx, gy - 220)
    time.sleep(0.05)
    s = app.state()
    saved_h = s["rects"]["panel"]["h"]

    # 開いた状態から最小の半分未満までドラッグして閉じる
    pg2 = s["rects"]["panelGrip"]
    gx2 = pg2["x"] + pg2["w"] // 2
    gy2 = pg2["y"] + pg2["h"] // 2
    status_y = s["rects"]["status"]["y"]
    post_drag_start(app.hwnd, gx2, gy2)
    post_drag_move(app.hwnd, gx2, status_y - 10)
    s = app.wait("底面を小さくドラッグして閉じる", lambda s: s["panel"] == "" and not s["rects"]["panel"]["visible"] and s, 5)
    c.ok("動かしている途中で底面パネルが閉じる", s["panel"] == "" and not s["rects"]["panel"]["visible"])
    post_drag_end(app.hwnd, gx2, status_y - 10)
    time.sleep(0.05)

    # 開き直したとき閉じる前の大きさで開く
    app.command("panel.toggle")
    s = app.wait("底面を開き直す", lambda s: s["panel"] != "" and s, 5)
    reopened_h = s["rects"]["panel"]["h"]
    c.ok("底面パネルが閉じる前の大きさで開き直す", abs(reopened_h - saved_h) <= 4, (saved_h, reopened_h))

    # 左パネル: 閉じた帯からドラッグで開く → 小さくドラッグして閉じる → 前の大きさで開き直す
    app.command("view.toggleTree")
    s = app.wait("左パネルを閉じる", lambda s: s["left"] == "" and s, 5)
    tg = s["rects"]["treeGrip"]
    c.ok("閉じた左パネルのつかむ帯が残る", tg["w"] > 0 and tg["h"] > 0, tg)
    app.shot("grips_closed")

    lx = tg["x"] + tg["w"] // 2
    ly = tg["y"] + tg["h"] // 2
    post_drag_start(app.hwnd, lx, ly)
    post_drag_move(app.hwnd, lx + 260, ly)
    s = app.wait("左ドラッグで開く", lambda s: s["left"] == "files" and s["rects"]["left"]["visible"] and s, 5)
    c.ok("閉じた左の帯をドラッグして開く", s["left"] == "files" and s["rects"]["left"]["w"] >= 200, s["rects"]["left"])
    post_drag_end(app.hwnd, lx + 260, ly)
    time.sleep(0.05)
    s = app.state()
    saved_w = s["rects"]["left"]["w"]

    tg2 = s["rects"]["treeGrip"]
    lx2 = tg2["x"] + tg2["w"] // 2
    ly2 = tg2["y"] + tg2["h"] // 2
    bar_right = s["rects"]["bar"]["x"] + s["rects"]["bar"]["w"]
    post_drag_start(app.hwnd, lx2, ly2)
    post_drag_move(app.hwnd, bar_right + 10, ly2)
    s = app.wait("左を小さくドラッグして閉じる", lambda s: s["left"] == "" and not s["rects"]["left"]["visible"] and s, 5)
    c.ok("動かしている途中で左パネルが閉じる", s["left"] == "" and not s["rects"]["left"]["visible"])
    post_drag_end(app.hwnd, bar_right + 10, ly2)
    time.sleep(0.05)

    app.command("view.toggleTree")
    s = app.wait("左を開き直す", lambda s: s["left"] == "files" and s, 5)
    reopened_w = s["rects"]["left"]["w"]
    c.ok("左パネルが閉じる前の大きさで開き直す", abs(reopened_w - saved_w) <= 4, (saved_w, reopened_w))


with App(exe, work / "data", proj, shots=work) as app:
    test_menu_and_toolbar(app)
    test_status_bar_problems(app)
    test_panel_maximize(app)
    test_grip_drag(app)

c.finish()
