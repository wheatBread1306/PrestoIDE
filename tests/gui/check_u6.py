"""U6: 全文検索、参照、リネーム、整形。  python tests/gui/check_u6.py --dir build-u6"""
from guilib import App, Checker, line_of, make_project, setup

exe, work = setup("u6")
c = Checker()
proj = make_project(work / "proj 日本")
main, shape, header = proj / "src/main.cpp", proj / "src/shape.cpp", proj / "src/shape.h"


def at(app, needle, offset=1):
    line = line_of(app.text(), needle)
    app.ask("caret", line=line, col=len(app.text().splitlines()[line].split(needle)[0].encode()) + offset)


def search(app):
    app.open(main, 0, 0)
    app.wait("一覧の準備", lambda s: s["search"]["ready"], 20)
    app.type("// area 未保存\n")
    app.key("Ctrl+Shift+F")
    s = app.state()
    c.ok("入力欄へ", s["left"] == "search" and s["focus"] == "panel")
    app.type("area")
    s = app.wait("結果", lambda s: not s["search"]["running"] and s["search"]["matches"] and s, 20)
    c.ok("未保存の内容も含む", s["search"]["files"] == 3 and s["search"]["matches"] == 4, s["search"])
    app.shot("search")
    app.key("Down")
    app.key("Down")
    app.key("Enter")
    app.wait("飛ぶ", lambda s: s["focus"] == "editor", 5)
    app.open(main, 0, 0)
    app.key("Ctrl+Y")
    app.command("file.saveAll")


def references(app):
    app.open(shape, 0, 0)
    app.wait("clangd", lambda s: s["code"]["running"] and s["code"]["analyzed"], 120)
    at(app, "area(")
    app.key("Alt+F7")
    app.wait("参照", lambda s: s["search"]["title"].startswith("参照") and s["search"]["matches"] >= 2, 60)
    app.shot("references")
    c.ok("参照", True)


def rename(app):
    app.open(shape, 0, 0)
    at(app, "area(")
    app.key("Shift+F6")
    app.wait("名前の入力", lambda s: s["dialog"], 20)
    app.shot("rename")
    app.type("menseki")  # 元の名前は全部選ばれている
    app.key("Enter")
    app.wait("書き換え", lambda s: "menseki(" in app.text(), 30)
    app.command("file.saveAll")
    texts = [f.read_text("utf-8") for f in (main, shape, header)]
    c.ok("全部のファイル", all("menseki(" in t and "area(" not in t for t in texts))


def format_file(app):
    app.open(shape, 0, 0)
    at(app, "return", 0)
    app.type("int   x=1 ;")
    app.key("Ctrl+Alt+L")
    app.wait("整形", lambda s: "int x = 1;" in app.text(), 20)
    app.key("Ctrl+Z")
    c.ok("1 回で戻る", "int   x=1 ;" in app.text())


with App(exe, work / "data", proj, shots=work) as app:
    for f in (search, references, rename, format_file):
        c.step(f.__name__, lambda: f(app))
c.finish()
