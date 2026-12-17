"""境界のドラッグの重さを測る (合否はなし)。
python tests/gui/bench_drag.py --dir build-dev [--exe <別の exe>]

自分が起動したウィンドウへ WM_MOUSEMOVE を SendMessage し、続けて描き直しを済ませるまでの時間を 1 歩ごとに測る。
マウスは動かさない。
"""
import ctypes
import statistics
import time

from guilib import App, make_project, send, setup, user32

WM_MOUSEMOVE, WM_LBUTTONDOWN, WM_LBUTTONUP, MK_LBUTTON = 0x0200, 0x0201, 0x0202, 0x0001
RDW_INVALIDATE, RDW_ALLCHILDREN, RDW_UPDATENOW = 0x0001, 0x0080, 0x0100
user32.RedrawWindow.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_uint]


def lp(x, y):
    return ((int(y) & 0xFFFF) << 16) | (int(x) & 0xFFFF)


def center(r):
    return (r["x"] + r["w"] // 2, r["y"] + r["h"] // 2)


def drag(app, start, points):
    """start で押し、points の順に動かす。1 歩の時間 (ms) の一覧。"""
    send(app.hwnd, WM_LBUTTONDOWN, MK_LBUTTON, lp(*start))
    times, moves = [], []
    for p in points:
        t = time.perf_counter()
        send(app.hwnd, WM_MOUSEMOVE, MK_LBUTTON, lp(*p))
        m = time.perf_counter()
        user32.RedrawWindow(app.hwnd, None, None, RDW_ALLCHILDREN | RDW_UPDATENOW)
        times.append((time.perf_counter() - t) * 1000)
        moves.append((m - t) * 1000)
    send(app.hwnd, WM_LBUTTONUP, 0, lp(*points[-1]))
    print(f"  うち配置 (WM_MOUSEMOVE の処理): 中央値 {statistics.median(moves):.1f}ms")
    return times


def report(name, times):
    times = sorted(times)
    print(f"{name}: 中央値 {statistics.median(times):.1f}ms  90% {times[int(len(times) * 0.9)]:.1f}ms  "
          f"最大 {times[-1]:.1f}ms  ({len(times)} 歩)")


exe, work = setup("bench_drag")
proj = make_project(work / "proj")
main = proj / "src/main.cpp"
with App(exe, work / "data", proj) as app:
    app.open(main, 0, 0)
    app.wait("起動完了", lambda s: s["startupMs"] >= 0, 10)
    time.sleep(1.0)

    def grip(name):
        g = app.state()["rects"][name]
        return g

    def bottom(panel, label):
        app.command(panel)
        app.wait(f"{label} を開く", lambda s: s["panel"] != "" and s, 10)
        time.sleep(0.8)
        gx, gy = center(app.state()["rects"]["panelGrip"])
        pts = [(gx, gy - 3 * i) for i in range(1, 61)] + [(gx, gy - 180 + 3 * i) for i in range(1, 61)]
        report(f"底面 ({label})", drag(app, (gx, gy), pts))

    bottom("panel.problems", "問題")
    bottom("terminal.focus", "ターミナル")
    app.type("1..5000\r")
    app.wait("履歴を 5000 行にする", lambda s: any("5000" in t["text"] for t in s["build"]["terminals"]), 20)
    time.sleep(0.5)
    gx, gy = center(app.state()["rects"]["panelGrip"])
    report("底面 (ターミナルの履歴 5000 行)", drag(app, (gx, gy), [(gx, gy - 3 * i) for i in range(1, 61)] + [(gx, gy - 180 + 3 * i) for i in range(1, 61)]))
    gx, gy = center(app.state()["rects"]["treeGrip"])
    pts = [(gx + 3 * i, gy) for i in range(1, 61)] + [(gx + 180 - 3 * i, gy) for i in range(1, 61)]
    report("左 (底面はターミナル)", drag(app, (gx, gy), pts))
    app.command("panel.hide")
    time.sleep(0.3)
    gx, gy = center(app.state()["rects"]["treeGrip"])
    report("左 (底面なし)", drag(app, (gx, gy), pts))
