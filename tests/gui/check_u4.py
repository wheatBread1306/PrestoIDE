"""U4: アセンブリの連動。  python tests/gui/check_u4.py --dir build-u4"""
from guilib import App, Checker, make_project, setup

exe, work = setup("u4")
c = Checker()
proj = make_project(work / "proj 日本")
shape, main = proj / "src/shape.cpp", proj / "src/main.cpp"
# スクロールの連動を見るための長いソース。5 行目 (0 始まりの 3) が area の return
shape.write_text('#include "shape.h"\n\nint area(const Shape& s) {\n    return s.width * s.height;\n}\n' + "".join(
    f"\nint f{i}(int a, int b) {{\n    int c = a * {i + 3};\n    return c / (b + {i});\n}}\n" for i in range(60)), "utf-8")


def follow(app):
    app.open(shape, 3, 4)
    app.key("Alt+2")
    s = app.wait("生成", lambda s: s["asm"]["status"] == "ok" and s["asm"]["rows"] and s, 180)
    c.ok("右に出る", s["side"] == "asm")
    c.ok("ソースに色がつく", any(t["line"] == 3 for t in s["tints"]))
    app.open(shape, 3, 4)
    h = app.wait("対応行", lambda s: s["asm"]["highlight"], 5)
    s = app.state()
    c.ok("対応行が見えている", s["asm"]["top"] <= h[0] < s["asm"]["top"] + s["asm"]["visibleRows"])
    app.shot("asm")


def scroll_both(app):
    def center(s):
        return s["firstLine"] + s["visibleLines"] // 2

    app.ask("scroll", line=200)
    app.wait("ソース → 右", lambda s: s["asm"]["centerSource"] and abs(s["asm"]["centerSource"] - 1 - center(s)) <= 8, 5)
    app.ask("asm", scroll=0)  # 右を利用者がスクロールしたのと同じ
    app.wait("右 → ソース", lambda s: s["firstLine"] < 40, 5)
    a = app.state()
    app.max_stall_ms(0.5)
    b = app.state()
    c.ok("行ったり来たりしない", (a["firstLine"], a["asm"]["top"]) == (b["firstLine"], b["asm"]["top"]) and b["asm"]["top"] == 0)
    app.ask("asm", select=b["asm"]["rows"] // 2)  # 右の行をクリックしたのと同じ
    app.wait("右の行 → ソース", lambda s: s["asm"]["highlight"] and s["firstLine"] > 40, 5)
    c.ok("連動", True)


def update_and_errors(app):
    app.open(shape, 3, 0)
    app.type("    // 追加\n")
    app.wait("未保存の表示", lambda s: "未保存" in s["asm"]["note"], 5)
    app.key("Ctrl+S")
    s = app.wait("保存で更新", lambda s: s["asm"]["status"] == "ok" and "未保存" not in s["asm"]["note"] and
                 not any(t["line"] == 3 for t in s["tints"]) and any(t["line"] == 4 for t in s["tints"]) and s, 60)
    rows = s["asm"]["rows"]
    app.type("oops\n")
    app.key("Ctrl+S")
    s = app.wait("エラー中", lambda s: s["asm"]["status"] == "stale" and s, 60)
    c.ok("前回の結果を残す", s["asm"]["rows"] == rows and "前回" in s["asm"]["note"], s["asm"]["note"])
    app.shot("stale")
    while "oops" in app.text():
        app.key("Ctrl+Z")
    app.key("Ctrl+S")
    app.wait("直ると戻る", lambda s: s["asm"]["status"] == "ok", 60)
    app.open(main, 0, 0)
    app.wait("ファイルを変えると追う", lambda s: s["asm"]["status"] == "ok" and "main.cpp" in s["asm"]["title"], 60)
    app.key("Alt+2")
    c.ok("Alt+2 で右へ", app.state()["focus"] == "side")
    app.key("Alt+2")
    s = app.state()
    c.ok("もう一度で閉じる", s["side"] == "" and not s["tints"] and s["focus"] == "editor")


with App(exe, work / "data", proj, shots=work) as app:
    for f in (follow, scroll_both, update_and_errors):
        c.step(f.__name__, lambda: f(app))
c.finish()
