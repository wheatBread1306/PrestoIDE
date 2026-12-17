"""U23: 右端のスクロールバーを 1 本にした目印の帯の操作。  python tests/gui/check_u23.py --dir build-dev"""
import ctypes
from ctypes import wintypes

from guilib import App, Checker, make_project, send, setup, user32

exe, work = setup("u23")
c = Checker()
proj = make_project(work / "proj")

GWL_STYLE = -16
WS_VSCROLL = 0x00200000
SCI_GETVSCROLLBAR = 2281
WM_MOUSEMOVE = 0x0200
WM_LBUTTONDOWN = 0x0201
WM_LBUTTONUP = 0x0202
WM_MOUSEWHEEL = 0x020A
MK_LBUTTON = 0x0001
WHEEL_DELTA = 120

user32.GetWindowLongW.argtypes = [wintypes.HWND, ctypes.c_int]
user32.GetWindowLongW.restype = wintypes.LONG

# 長いファイル (300 行) と短いファイル (5 行)
long_file = proj / "src/long_file.cpp"
long_lines = ["#include <vector>", "int f() {"]
for i in range(1, 297):
    long_lines.append(f"    int line_{i:03d} = {i};")
long_lines += ["    return line_001;", "}"]
long_file.write_text("\n".join(long_lines) + "\n", "utf-8", newline="\n")

short_file = proj / "src/short_file.cpp"
short_file.write_text("int a = 1;\nint b = 2;\nint c = 3;\n", "utf-8", newline="\n")


def lparam_xy(x, y):
    return ((int(y) & 0xFFFF) << 16) | (int(x) & 0xFFFF)


def check_scrollbar(app):
    app.open(long_file, 0, 0)
    s = app.wait("長いファイルが開きつまみが出る",
                 lambda s: s["overview"]["thumb"]["visible"] and s["overview"]["heightPx"] > 100 and s, 10)
    sci_hwnd = s["groups"][0]["sciHwnd"]
    ov = s["overview"]
    ov_hwnd = ov["hwnd"]

    # (a) Scintilla の縦スクロールバーが無い
    style = user32.GetWindowLongW(sci_hwnd, GWL_STYLE)
    vscroll = send(sci_hwnd, SCI_GETVSCROLLBAR)
    c.ok("Scintilla に WS_VSCROLL が無い", (style & WS_VSCROLL) == 0, hex(style))
    c.ok("SCI_GETVSCROLLBAR が 0", vscroll == 0, vscroll)
    c.ok("長いファイルでつまみがある", ov["thumb"]["visible"] and ov["thumb"]["height"] >= 20.0, ov["thumb"])
    app.shot("scrollbar_top")

    # (b) つまみをドラッグすると先頭行が動き、カーソルは動かない
    caret_before = s["caret"]
    x = max(ov["widthPx"] // 2, 1)
    y_start = ov["thumb"]["topPx"] + max(ov["thumb"]["heightPx"] // 2, 2)
    y_mid = min(ov["heightPx"] - 4, y_start + ov["heightPx"] // 4)
    y_end = min(ov["heightPx"] - 4, y_start + ov["heightPx"] // 2)
    app.post(WM_MOUSEMOVE, 0, lparam_xy(x, y_start), ov_hwnd)
    app.post(WM_LBUTTONDOWN, MK_LBUTTON, lparam_xy(x, y_start), ov_hwnd)
    app.post(WM_MOUSEMOVE, MK_LBUTTON, lparam_xy(x, y_mid), ov_hwnd)
    app.post(WM_MOUSEMOVE, MK_LBUTTON, lparam_xy(x, y_end), ov_hwnd)
    app.post(WM_LBUTTONUP, 0, lparam_xy(x, y_end), ov_hwnd)
    s_drag = app.wait("ドラッグで先頭行が動く", lambda s: s["firstLine"] > 50 and s, 10)
    c.ok("つまみのドラッグで先頭行が動く", s_drag["firstLine"] > 50, s_drag["firstLine"])
    c.ok("ドラッグでカーソルは動かない", s_drag["caret"] == caret_before, (s_drag["caret"], caret_before))
    c.ok("つまみの位置も下へ動く", s_drag["overview"]["thumb"]["top"] > ov["thumb"]["top"] + 20.0,
         (ov["thumb"]["top"], s_drag["overview"]["thumb"]["top"]))
    app.shot("scrollbar_dragged")

    # (c) 帯の下の方 (つまみ以外) をクリックするとその辺りが画面の中央に来る (カーソルは動かない)
    y_click = int(ov["heightPx"] * 0.85)
    app.click(ov_hwnd, x, y_click)
    total_lines = len(long_lines) + 1
    expected_center = int(round(0.85 * total_lines))
    vis = s_drag["visibleLines"]
    expected_first = max(0, min(total_lines - vis, expected_center - vis // 2))
    s_click = app.wait("下の方をクリックするとその辺りが中央に来る",
                       lambda s: abs(s["firstLine"] - expected_first) <= 15 and s, 10)
    c.ok("帯クリックでその辺りが中央に来る", abs(s_click["firstLine"] - expected_first) <= 15,
         (s_click["firstLine"], expected_first))
    c.ok("帯クリックでカーソルは動かない", s_click["caret"] == caret_before, (s_click["caret"], caret_before))
    app.shot("scrollbar_clicked")

    # (d) 帯の上でホイールを回すとスクロールする
    first_before_wheel = s_click["firstLine"]
    rc = wintypes.RECT()
    user32.GetWindowRect(ov_hwnd, ctypes.byref(rc))
    sx = (rc.left + rc.right) // 2
    sy = (rc.top + rc.bottom) // 2
    # 上方向へ回す (正の delta)
    wp_up = (WHEEL_DELTA & 0xFFFF) << 16
    app.post(WM_MOUSEWHEEL, wp_up, lparam_xy(sx, sy), ov_hwnd)
    s_wheel = app.wait("帯の上のホイールでスクロールする", lambda s: s["firstLine"] < first_before_wheel and s, 10)
    c.ok("帯の上でホイールを回すとスクロールする", s_wheel["firstLine"] < first_before_wheel,
         (first_before_wheel, s_wheel["firstLine"]))
    c.ok("ホイールでもカーソルは動かない", s_wheel["caret"] == caret_before, (s_wheel["caret"], caret_before))

    # (e) 行数が少ないとつまみが無い
    app.open(short_file, 0, 0)
    s_short = app.wait("短いファイルでつまみが消える",
                       lambda s: s["active"].endswith("short_file.cpp") and not s["overview"]["thumb"]["visible"] and s, 10)
    c.ok("行数が少ないとつまみが無い", not s_short["overview"]["thumb"]["visible"] and s_short["overview"]["thumb"]["height"] == 0,
         s_short["overview"]["thumb"])
    app.shot("scrollbar_short")


with App(exe, work / "data", proj, shots=work) as app:
    c.step("scrollbar", lambda: check_scrollbar(app))
c.finish()
