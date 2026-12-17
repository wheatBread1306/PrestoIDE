"""U30: ファイルのドラッグ＆ドロップ (ツリーの中の移動とコピー、外からツリーへのコピー、エディターへの分割と位置指定、ターミナルへのパス)。
OLE のドラッグは PostMessage で起こせないので、落とした後の処理をテスト用の op dropFiles で直接呼ぶ。
python tests/gui/check_u30.py --dir build-dev
"""
import ctypes
import os
import time
from pathlib import Path

from guilib import App, Checker, make_project, setup

user32 = ctypes.WinDLL("user32")
user32.GetDpiForWindow.argtypes = [ctypes.c_void_p]
user32.GetDpiForWindow.restype = ctypes.c_uint

exe, work = setup("u30")
c = Checker()
proj = make_project(work / "proj")
(proj / "docs").mkdir()
(proj / "docs/readme.txt").write_text("readme\n", "utf-8")
(proj / "lib").mkdir()
(proj / "lib/util.h").write_text("#pragma once\n", "utf-8")
outside = work / "outside"
outside.mkdir()
(outside / "extra.txt").write_text("extra\n", "utf-8")


def same(a, b):
    return a is not None and b is not None and os.path.normcase(os.path.normpath(a)) == os.path.normcase(os.path.normpath(b))


def tree_row(s, name):
    """ツリーの行 (表示文字列の配列) から名前の行番号を探す。"""
    rows = s["tree"]
    for i, r in enumerate(rows):
        text = r if isinstance(r, str) else r.get("text", "")
        if text.strip().endswith(name):
            return i
    return -1


def wait_file(path, exists=True, timeout=10):
    end = time.time() + timeout
    while time.time() < end:
        if Path(path).exists() == exists:
            return True
        time.sleep(0.05)
    return False


with App(exe, work / "data", proj, shots=work) as app:
    s = app.wait("ツリーが出る", lambda st: tree_row(st, "docs") >= 0 and tree_row(st, "lib") >= 0 and st, 10)

    # ---- ツリーの中 ----
    docs_row = tree_row(s, "docs")
    readme = proj / "docs/readme.txt"
    r = app.ask("dropFiles", target="tree", paths=[str(proj / "lib")], row=docs_row, fromTree=True, preview=True)
    c.ok("フォルダーの上で移動の案内と強調", r["effect"] == "move" and r["highlight"] == docs_row, r)
    app.shot("tree-highlight")

    r = app.ask("dropFiles", target="tree", paths=[str(proj / "docs")], row=docs_row, fromTree=True, preview=True)
    c.ok("自分自身へは落とせない", r["effect"] == "none", r)
    r = app.ask("dropFiles", target="tree", paths=[str(readme)], row=docs_row, fromTree=True, preview=True)
    c.ok("同じフォルダーへの移動は不可", r["effect"] == "none", r)
    r = app.ask("dropFiles", target="tree", paths=[str(readme)], row=docs_row, fromTree=True, ctrl=True, preview=True)
    c.ok("同じフォルダーでも Ctrl のコピーは可", r["effect"] == "copy", r)
    app.ask("dropFiles", target="tree", paths=[], row=-1, preview=True)

    # 開いているファイルを含むフォルダーを移動すると、タブが付け替わる
    util = proj / "lib/util.h"
    app.open(util, 0, 0)
    app.wait("util.h を開く", lambda st: same(st["active"], str(util)) and st, 5)
    r = app.ask("dropFiles", target="tree", paths=[str(proj / "lib")], row=docs_row, fromTree=True)
    c.ok("lib を docs へ移動", r["effect"] == "move", r)
    moved_util = proj / "docs/lib/util.h"
    c.ok("ファイルが移動した", wait_file(moved_util) and not (proj / "lib").exists())
    s = app.wait("タブが新しいパスに", lambda st: same(st["active"], str(moved_util)) and st, 10)
    c.ok("開いていたタブが付け替わる", same(s["active"], str(moved_util)), s["active"])

    # Ctrl でコピー (根へ)
    r = app.ask("dropFiles", target="tree", paths=[str(readme)], row=-1, fromTree=True, ctrl=True)
    c.ok("Ctrl で根へコピー", r["effect"] == "copy" and wait_file(proj / "readme.txt") and readme.exists(), r)

    # ---- 外からツリーへ (常にコピー) ----
    s = app.state()
    docs_row = tree_row(s, "docs")
    r = app.ask("dropFiles", target="tree", paths=[str(outside / "extra.txt")], row=docs_row, fromTree=False)
    c.ok("外から docs へコピー", r["effect"] == "copy" and wait_file(proj / "docs/extra.txt") and (outside / "extra.txt").exists(), r)

    # ---- エディター ----
    app.open(proj / "src/main.cpp", 0, 0)
    s = app.wait("main.cpp", lambda st: len(st["groups"]) == 1 and len(st["groups"][0]["tabs"]) >= 2 and st, 5)
    scale = user32.GetDpiForWindow(app.hwnd) / 96.0
    g = s["groups"][0]
    gx, gy, gw, gh = g["rect"]
    shape_h = str(proj / "src/shape.h")
    rx, ry = (gx + gw - 20) / scale, (gy + gh / 2) / scale
    r = app.ask("dropFiles", target="editor", paths=[shape_h], x=rx, y=ry, preview=True)
    c.ok("右端で分割の案内", r["zone"] == "right", r)
    r = app.ask("dropFiles", target="editor", paths=[str(proj / "src")], x=rx, y=ry, preview=True)
    c.ok("フォルダーだけなら落とせない", r["effect"] == "none", r)
    app.ask("dropFiles", target="editor", paths=[shape_h], x=rx, y=ry)
    s = app.wait("右に分割して開く", lambda st: len(st["groups"]) == 2 and st, 5)
    right = max(s["groups"], key=lambda gg: gg["rect"][0])
    c.ok("右のグループに shape.h", any(same(t.get("path"), shape_h) for t in right["tabs"]), right["tabs"])

    # 左のグループのタブ列の先頭へ
    left = min(s["groups"], key=lambda gg: gg["rect"][0])
    t0 = left["tabs"][0]
    tx, ty = (t0["rect"][0] + 3) / scale, (t0["rect"][1] + t0["rect"][3] / 2) / scale
    shape_cpp = str(proj / "src/shape.cpp")
    r = app.ask("dropFiles", target="editor", paths=[shape_cpp], x=tx, y=ty, preview=True)
    c.ok("タブ列の先頭の案内", r["zone"] == "tabbar" and r["insertIndex"] == 0, r)
    app.ask("dropFiles", target="editor", paths=[shape_cpp], x=tx, y=ty)
    s = app.wait("タブ列の先頭に入る",
                 lambda st: any(same(gg["tabs"][0].get("path"), shape_cpp) for gg in st["groups"] if gg["tabs"]) and st, 5)
    c.ok("shape.cpp が先頭のタブ", any(same(gg["tabs"][0].get("path"), shape_cpp) for gg in s["groups"] if gg["tabs"]))
    app.shot("editor-drop")

    # ---- ターミナル ----
    app.key("Alt+F12")
    s = app.wait("ターミナル", lambda st: st["panel"] == "terminal" and st["build"]["terminals"]
                 and st["build"]["terminals"][0]["text"].strip() and st, 20)
    spaced = outside / "with space.txt"
    spaced.write_text("x\n", "utf-8")
    r = app.ask("dropFiles", target="terminal", paths=[str(spaced)])
    c.ok("ターミナルへ落とせる", r["effect"] == "link", r)
    s = app.wait("パスが入る", lambda st: "with space.txt" in st["build"]["terminals"][0]["text"] and st, 10)
    c.ok("ターミナルに引用符つきのパス", f'"{spaced}"' in s["build"]["terminals"][0]["text"].replace("\n", ""),
         s["build"]["terminals"][0]["text"][-300:])
    app.shot("terminal-drop")

c.finish()
