"""U17: ターミナルのパスを Ctrl+クリックで開く (行番号つき、行番号なし、全角の括弧の中、日本語のファイル名)。
python tests/gui/check_u17.py --dir build-dev

画面の桁と行の大きさは、pwsh に列数と行数を出させてウィンドウの大きさから求める。操作は自分のウィンドウへの PostMessage だけ。
"""
import ctypes
import re
import time
from ctypes import wintypes
from pathlib import Path

from guilib import App, Checker, make_project, setup, user32
user32.GetParent.restype = wintypes.HWND; user32.GetParent.argtypes = [wintypes.HWND]
user32.GetClientRect.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.RECT)]
ENUM = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
exe, work = setup("u17")
c = Checker()
proj = make_project(work / "proj")
(proj / "docs").mkdir(exist_ok=True); (proj / "docs" / "メモ.md").write_text("# hi\n", encoding="utf-8")
# Claude Code と同じく VT 入力を有効にしてマウスの報告を求め、動いている間に押させるためのもの。
# pwsh から ESC[?1000h を書くだけでは ConPTY が通さず、報告にならない
(work / "hold_mouse.py").write_text("""import ctypes, os, sys, time
k = ctypes.windll.kernel32
h = k.GetStdHandle(-10)
mode = ctypes.c_uint()
k.GetConsoleMode(h, ctypes.byref(mode))
k.SetConsoleMode(h, mode.value | 0x0200)  # ENABLE_VIRTUAL_TERMINAL_INPUT
sys.stdout.write("\\x1b[2J\\x1b[H\\x1b[?1000h\\x1b[?1006h" + sys.argv[1] + "\\r\\n")
size = os.get_terminal_size()
sys.stdout.write(f"{sys.argv[2]} {size.columns}x{size.lines}\\r\\n")
sys.stdout.flush()
sys.stdin.readline()  # Enter で終わる
sys.stdout.write("\\x1b[?1006l\\x1b[?1000l")
""", encoding="utf-8")
# 最後の 2 つは、マウスを使うプログラム (Claude Code など) と同じく、マウスの報告を有効にしてから試す
cases = [("docs/メモ.md を見る", "docs", "docs/メモ.md", False), ("インストーラー（src\\shape.h）はある", "shape", "src/shape.h", False),
         ("src/main.cpp:3 error", "main", "src/main.cpp", False),
         ("報告中: docs/メモ.md を見る", "docs", "docs/メモ.md", True), ("報告中 src/shape.h:2", "shape", "src/shape.h", True)]
with App(exe, work / "data", proj) as app:
    app.open(proj / "CMakeLists.txt", 0, 0)
    app.wait("起動", lambda s: s["startupMs"] >= 0, 10)
    app.command("terminal.focus")
    s = app.wait("シェル", lambda s: s["build"]["terminals"] and "PS " in s["build"]["terminals"][0]["text"] and s, 20)
    lst = int(s["build"]["terminal"]["hwnd"]); cont = user32.GetParent(lst)
    kids = []; user32.EnumChildWindows(cont, ENUM(lambda h, _: kids.append(h) or True), 0)
    view = [h for h in kids if h != lst][0]
    holding = False
    for n, (text, word, expected, mouse) in enumerate(cases):
        for _ in range(3):
            if app.state()["focus"] == "terminal": break
            app.command("terminal.focus"); time.sleep(0.3)
        if holding:  # 前の hold_mouse.py を終わらせる
            app.key("Enter")
            app.wait("hold_mouse.py の終了", lambda s: not s["build"]["terminals"][0].get("mouse") and s, 10)
            time.sleep(0.5)
        holding = mouse
        if mouse:
            app.type(f"cls; python {work / 'hold_mouse.py'} \"{text}\" SIZE{n}")
        else:
            app.type(f"cls; $w=$Host.UI.RawUI.WindowSize; Write-Output \"{text}\"; Write-Output \"SIZE{n} $($w.Width)x$($w.Height)\"")
        app.key("Enter")
        s = app.wait("出力", lambda s: re.search(rf"SIZE{n} (\d+)x(\d+)", s["build"]["terminals"][0]["text"].split("cls;")[-1]) and s, 15)
        m = re.search(rf"SIZE{n} (\d+)x(\d+)", s["build"]["terminals"][0]["text"].split("cls;")[-1])
        cols, rows = int(m.group(1)), int(m.group(2))
        r = wintypes.RECT(); user32.GetClientRect(view, ctypes.byref(r))
        cw, ch = r.right / cols, r.bottom / rows
        if mouse:
            c.ok(f"マウスの報告中になる: {text}", s["build"]["terminals"][0].get("mouse"), s["build"]["terminals"][0].get("mouse"))
        # 画面の 1 行目が text。全角は 2 桁
        col = sum(2 if ord(c) > 0x2000 else 1 for c in text[:text.index(word)]) + 1
        x, y = int((col + 0.5) * cw), int(0.5 * ch)
        lp = (y << 16) | x
        app.post(0x0200, 0x0008, lp, view); app.post(0x0201, 0x0009, lp, view); app.post(0x0202, 0x0008, lp, view)
        time.sleep(1.0)
        s = app.state()
        active = s.get("active") or ""
        app.open(proj / "CMakeLists.txt", 0, 0)  # 次の確認のため、開いているものを戻す
        c.ok(f"Ctrl+クリックで開く: {text}", active and Path(active) == (proj / expected), (active, f"cell {cw:.1f}x{ch:.1f}"))

c.finish()
