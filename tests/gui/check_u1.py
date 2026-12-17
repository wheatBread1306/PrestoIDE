"""U1: ウィンドウの骨組み、タブ、編集、保存、検索、前回の復元。  python tests/gui/check_u1.py --dir build-u1"""
import ctypes
import time
from pathlib import Path

from guilib import App, Checker, line_of, make_project, setup

exe, work = setup("u1")
c = Checker()
proj = make_project(work / "日本 語 proj")
main, header = proj / "src/main.cpp", proj / "src/shape.h"
sjis = proj / "src/sjis.cpp"
sjis.write_bytes("// 日本語の注釈\r\nint a;\r\n".encode("cp932"))


def same(a, b):
    return a is not None and Path(a) == Path(b)


def editing(app):
    s = app.wait("ツリー", lambda s: s["tree"] and s, 5)
    c.ok("フォルダを開く", same(s["root"], proj) and any("src" in r for r in s["tree"]))
    app.open(main, 4, 2)
    s = app.state()
    c.ok("タブとカーソル", same(s["active"], main) and s["caret"] == {"line": 4, "col": 2} and s["focus"] == "editor")
    c.ok("文字コードと改行の表示", (s["encoding"], s["eol"]) == ("UTF-8", "LF"))
    app.shot("editor")
    app.open(main, 0, 0)
    before = app.text()
    app.type("// あいう\n")
    s = app.state()
    c.ok("入力すると未保存", s["tabs"][0]["dirty"] and app.text() == "// あいう\n" + before)
    app.key("Ctrl+S")
    c.ok("保存", main.read_bytes() == ("// あいう\n" + before).encode() and not app.state()["tabs"][0]["dirty"])
    for _ in range(10):  # 何回に分かれて戻ってもよい
        if app.text() == before:
            break
        app.key("Ctrl+Z")
    c.ok("元に戻す", app.text() == before)
    app.key("Ctrl+S")


def line_commands(app):
    app.open(main, line_of(app.text(), "int sum = 0;"), 4)
    before = app.text()
    app.key("Ctrl+D")
    c.ok("行の複製", app.text().count("int sum = 0;") == 2)
    app.key("Ctrl+Y")
    c.ok("行の削除", app.text() == before)
    app.open(main, line_of(before, "int sum = 0;"), 4)
    app.key("Ctrl+Slash")
    c.ok("コメント", "//" in app.text().splitlines()[line_of(app.text(), "int sum = 0;")])
    app.key("Ctrl+Z")
    c.ok("取り消しで元どおり", app.text() == before)


def encodings(app):
    app.open(sjis, 1, 0)
    s = app.state()
    c.ok("Shift_JIS を読む", s["encoding"] == "Shift_JIS" and s["eol"] == "CRLF" and "日本語の注釈" in app.text())
    app.type("int b;\n")
    app.key("Ctrl+S")
    c.ok("Shift_JIS のまま保存", sjis.read_bytes() == "// 日本語の注釈\r\nint b;\r\nint a;\r\n".encode("cp932"))


def disk_changes(app):
    app.open(header, 1, 0)
    header.write_bytes(header.read_bytes() + "// 外で追加\n".encode())
    app.wait("外の変更を読み直す", lambda s: "外で追加" in app.text(), 5)
    c.ok("外の変更を読み直す", not any(t["dirty"] for t in app.state()["tabs"]))
    app.type("int mine;\n")
    header.write_text("// 全部変わった\n", "utf-8")
    n = app.wait("未保存なら帯を出す", lambda s: s["notices"], 5)
    c.ok("未保存なら帯を出す", "int mine;" in app.text(), n[0]["text"])
    app.shot("notice")
    app.ask("notice", id=n[0]["id"], action=0)
    c.ok("読み直す", "全部変わった" in app.text() and not app.state()["notices"])


def finding(app):
    app.open(main, 0, 0)
    app.key("Ctrl+F")
    c.ok("検索欄にフォーカス", app.state()["focus"] == "find")
    app.type("sum")
    n = app.text().lower().count("sum")
    c.ok("件数", app.wait("件数", lambda s: s["find"]["count"], 5) == n, n)
    app.shot("find")
    app.key("Enter")
    s = app.state()
    c.ok("一致を選択", s["selection"][0] >= line_of(app.text(), "sum") and s["selection"][3] - s["selection"][1] == 3, s["selection"])
    app.key("Esc")
    c.ok("Esc で編集へ", app.state()["focus"] == "editor" and not app.state()["find"]["visible"])


def palettes(app):
    app.key("Ctrl+Shift+N")
    app.type("shcpp")
    v = app.wait("ファイルへ移動", lambda s: s["pick"] and s["pick"]["visible"], 5)
    c.ok("ファイルの絞り込み", "shape.cpp" in v[0], v[:3])
    app.shot("pick")
    app.key("Enter")
    app.wait("開く", lambda s: same(s["active"], proj / "src/shape.cpp"), 5)
    app.key("Ctrl+Shift+A")
    app.type("すべて保存")
    v = app.wait("コマンド", lambda s: s["pick"] and s["pick"]["visible"], 5)
    c.ok("コマンドの検索", "保存" in v[0], v[:3])
    app.key("Esc")
    c.ok("閉じて編集へ", app.state()["pick"] is None and app.state()["focus"] == "editor")
    app.key("Ctrl+G")
    app.type("2")
    app.key("Enter")
    c.ok("行へ移動", app.state()["caret"]["line"] == 1)


def focus_and_tabs(app):
    app.key("Alt+1")
    c.ok("Alt+1 でツリー", app.state()["focus"] == "tree")
    app.shot("tree")
    app.key("Alt+1")
    c.ok("もう一度で編集へ", app.state()["focus"] == "editor")
    a = app.state()["active"]
    app.key("Ctrl+Tab")
    b = app.state()["active"]
    app.key("Ctrl+Tab")
    c.ok("Ctrl+Tab で行き来", a != b and app.state()["active"] == a)
    app.open(main, 5, 0)
    app.type("x")
    app.key("Ctrl+F4")
    d = app.wait("未保存の確認", lambda s: s["dialog"], 5)
    c.ok("未保存の確認", len(d["buttons"]) == 3, d["buttons"])
    app.shot("confirm")
    for hwnd, _ in app.windows():
        if hwnd != app.hwnd:
            app.shot("confirm_window", hwnd)
    app.key("Esc")
    app.wait("取り消せる", lambda s: s["dialog"] is None, 5)
    c.ok("取り消すとタブが残る", any(same(t["path"], main) for t in app.state()["tabs"]))
    app.key("Ctrl+Z")
    app.command("file.saveAll")


def menu_and_undo(app):
    m = app.ask("menu")
    c.ok("分類なしのコマンドがない", m["unclassified"] == [], m["unclassified"])
    items = m["items"]
    c.ok("メニュー先頭にコマンドを探す", len(items) >= 2 and items[0]["id"] == "app.commands" and items[1]["text"] == "")
    submenus = {i["text"]: i.get("children", []) for i in items if i.get("children")}
    expected = ["ファイル", "編集", "移動", "コード", "表示", "ビルド", "デバッグ", "ソース管理"]
    c.ok("全分類のサブメニューがある", all(name in submenus and len(submenus[name]) > 0 for name in expected), list(submenus.keys()))
    all_ids = [i["id"] for i in items if i["id"]] + [ch["id"] for chs in submenus.values() for ch in chs if ch["id"]]
    c.ok("hidden な重複コマンドはメニューに出ない", "go.fileInTerminal" not in all_ids)
    c.ok("ショートカットがタブ区切りで付く", "\t" in items[0]["text"], items[0]["text"])

    def button(s, cmd_id):
        return next((b for b in s["toolbar"] if b["command"] == cmd_id), None)

    def press_toolbar(cmd_id):
        app.ask("toolbar", id=cmd_id)
        app._settle()

    shape_cpp = proj / "src/shape.cpp"
    app.open(shape_cpp, 0, 0)
    s = app.state()
    c.ok("ツールバーに≡がある", any(b["kind"] == "menu" for b in s["toolbar"]))
    u, r = button(s, "edit.undo"), button(s, "edit.redo")
    c.ok("編集前は undo/redo が無効", u is not None and not u["enabled"] and r is not None and not r["enabled"], (u, r))
    before = app.text()
    app.type("x")
    s = app.state()
    u, r = button(s, "edit.undo"), button(s, "edit.redo")
    c.ok("入力後は undo が有効、redo が無効", u["enabled"] and not r["enabled"], (u, r))
    app.key("Alt+1")
    c.ok("ツリーへフォーカス移動", app.state()["focus"] == "tree")
    press_toolbar("edit.undo")
    s = app.state()
    c.ok("undo ボタンで元に戻り編集へフォーカス", app.text() == before and s["focus"] == "editor", s["focus"])
    u, r = button(s, "edit.undo"), button(s, "edit.redo")
    c.ok("undo 後は undo が無効、redo が有効", not u["enabled"] and r["enabled"], (u, r))
    press_toolbar("edit.redo")
    s = app.state()
    c.ok("redo ボタンでやり直し", app.text() == "x" + before and s["focus"] == "editor")
    u, r = button(s, "edit.undo"), button(s, "edit.redo")
    c.ok("redo 後は undo が有効、redo が無効", u["enabled"] and not r["enabled"], (u, r))
    # 検索欄での Ctrl+Z が編集を戻さないこと
    app.key("Ctrl+F")
    app.type("area")
    app.key("Ctrl+Z")
    app.key("Esc")
    c.ok("検索欄の Ctrl+Z は編集に影響しない", app.text() == "x" + before)
    app.key("Ctrl+Z")
    c.ok("Ctrl+Z で戻る", app.text() == before)
    app.key("Ctrl+Shift+Z")
    c.ok("Ctrl+Shift+Z でやり直す", app.text() == "x" + before)
    app.key("Ctrl+Z")


def resize(app):
    for w, h in ((700, 420), (2200, 1300), (1400, 900)):
        ctypes.windll.user32.SetWindowPos(ctypes.c_void_p(app.hwnd), None, 0, 0, w, h, 0x0016)
        time.sleep(0.2)
        app.shot(f"size_{w}")
    c.ok("大きさを変えても動く", app.state()["pending"] == 0)


with App(exe, work / "data", proj, shots=work) as app:
    for f in (editing, line_commands, encodings, disk_changes, finding, palettes, focus_and_tabs, menu_and_undo, resize):
        c.step(f.__name__, lambda: f(app))

    def quit_app():
        app.open(main, 7, 1)
        c.ok("閉じる", app.close() == 0)

    c.step("閉じる", quit_app)


def restore():
    with App(exe, work / "data", shots=work) as app:  # 引数なし
        s = app.wait("前回の復元", lambda s: s["active"] and s, 5)
        c.ok("前回のフォルダとファイル", same(s["root"], proj) and same(s["active"], main) and s["caret"] == {"line": 7, "col": 1})
        c.ok("タブの復元", len(s["tabs"]) >= 3)
        time.sleep(1)
        c.ok("起動から入力可能まで 200ms", app.state()["startupMs"] <= 200, app.state()["startupMs"])
        c.ok("メモリ 50MB 以内", app.memory_mb() <= 50, f"{app.memory_mb():.1f}MB")


def welcome():
    with App(exe, work / "data-empty", shots=work) as app:
        s = app.state()
        c.ok("最初の画面", s["welcome"] is True)
        c.ok("最初の画面でも≡が出る", any(b["kind"] == "menu" for b in s["toolbar"]))
        app.shot("welcome")
    with App(exe, work / "data-file", main, shots=work) as app:
        s = app.state()
        c.ok("ファイルを渡す", same(s["root"], proj) and same(s["active"], main))


def many_posts():
    """大量の Post があっても入力が止まらない。op "flood" は、別スレッドから小さな仕事を count 件積む。"""
    with App(exe, work / "data", proj, shots=work) as app:
        app.ask("flood", count=300000)
        ms = app.max_stall_ms(1.5)
        c.ok("大量の Post の間も返事が速い", ms < 60, f"{ms:.0f}ms")


c.step("restore", restore)
c.step("welcome", welcome)
c.step("many_posts", many_posts)
c.finish()
