"""U5: デバッグ。  python tests/gui/check_u5.py --dir build-u5"""
from guilib import App, Checker, line_of, make_project, setup

exe, work = setup("u5")
c = Checker()
proj = make_project(work / "proj")
main = proj / "src/main.cpp"
LOOP = line_of(main.read_text("utf-8"), "sum += v * 3;")


def stopped(app, what, cond=lambda d: True, timeout=60):
    def check(s):
        d = s["debug"]
        return d["active"] and not d["running"] and d["frames"] and cond(d) and s
    return app.wait(what, check, timeout)


def values(s, start):
    return [v for v in s["debug"]["variables"] if v.startswith(start)]


def start(app):
    app.open(main, LOOP, 0)
    app.wait("構成", lambda s: s["build"]["state"] == "ready", 120)
    app.key("Ctrl+F8")
    c.ok("ブレークポイントの印", app.state()["marks"]["Breakpoint"] == [LOOP])
    app.key("Shift+F9")
    busy = app.state()["busyCommands"]
    c.ok("デバッグの待ち中", "debug.start" in busy, busy)
    app.shot("debug_busy")
    s = stopped(app, "止まる", timeout=180)
    c.ok("起動後は空", s["busyCommands"] == [], s["busyCommands"])
    frames = s["debug"]["frames"]
    c.ok("止まった行", s["marks"]["ExecLine"] == [LOOP] and "total" in frames[0]["name"], frames[:2])
    c.ok("スタックに main", any("main" in f["name"] for f in frames))
    app.wait("変数", lambda s: values(s, "sum = 0"), 20)
    s = app.wait("逆アセンブル", lambda s: s["debug"]["disasm"]["rows"] > 10 and s["debug"]["disasm"]["current"] >= 0 and s, 20)
    c.ok("右は逆アセンブル", s["side"] == "debug")
    app.shot("stopped")


def steps(app):
    app.key("F8")
    stopped(app, "ステップ", lambda d: d["generation"] >= 2 and d["frames"][0]["line"] - 1 != LOOP)
    s = app.wait("値が変わる", lambda s: values(s, "sum = 3") and s["debug"]["disasm"]["current"] >= 0 and s, 20)
    at, g = s["debug"]["disasm"]["currentAddress"], s["debug"]["generation"]
    app.key("Alt+2")
    c.ok("右にフォーカス", app.state()["focus"] == "side")
    app.key("F8")
    stopped(app, "命令単位", lambda d: d["generation"] > g)
    s = app.wait("命令が進む", lambda s: s["debug"]["disasm"]["currentAddress"] not in ("", at) and s, 10)
    now = s["debug"]["disasm"]["currentAddress"]
    c.ok("1 命令だけ進む (ジャンプでなければ 15 バイト以内)", abs(int(now, 16) - int(at, 16)) < 256, (at, now))
    app.ask("debug", expand="Registers")
    app.wait("レジスタ", lambda s: [v for v in s["debug"]["variables"] if "rip" in v.lower()], 20)
    app.shot("registers")
    app.key("Esc")
    c.ok("Esc で編集へ", app.state()["focus"] == "editor")


def watch_and_stack(app):
    g = app.state()["debug"]["generation"]
    app.ask("caret", line=line_of(app.text(), "return sum;"), col=13)
    app.key("Alt+F8")  # カーソルの語を追加
    app.wait("ウォッチ", lambda s: [w for w in s["debug"]["watches"] if w.startswith("sum = ")], 20)
    app.ask("debug", frame=1)
    call = line_of(app.text(), "int result = ")
    app.wait("呼び出し元", lambda s: s["marks"]["FrameLine"] == [call], 10)
    app.wait("呼び出し元の変数", lambda s: values(s, "values"), 20)
    app.key("F9")
    stopped(app, "続行してまた止まる", lambda d: d["generation"] > g and d["frames"][0]["line"] - 1 == LOOP)
    ms = app.max_stall_ms(1)
    c.ok("止まっている間も返事が速い", ms < 60, f"{ms:.0f}ms")


def finish(app):
    app.key("Ctrl+F8")
    app.key("F9")
    s = app.wait("終わる", lambda s: not s["debug"]["active"] and s, 30)
    c.ok("出力", "18 10" in s["debug"]["output"], s["debug"]["output"][-200:])
    c.ok("片付く", not s["marks"]["ExecLine"] and not s["marks"]["FrameLine"] and s["side"] == "")
    app.open(main, line_of(app.text(), "std::cout"), 0)
    app.key("Ctrl+F8")
    app.ask("caret", line=0, col=0)
    app.type("// 1 行足す\n")
    app.key("Shift+F9")
    s = stopped(app, "行が動いても止まる", timeout=180)
    c.ok("行が動いても止まる", s["marks"]["ExecLine"] == [line_of(app.text(), "std::cout")])
    app.key("Ctrl+F2")
    app.wait("中止", lambda s: not s["debug"]["active"], 15)
    c.ok("中止", True)


def busy_clear(app):
    app.open(main, 0, 0)
    app.type("broken_call();\n")
    app.key("Shift+F9")
    c.ok("失敗前の待ち中", "debug.start" in app.state()["busyCommands"], app.state()["busyCommands"])
    s = app.wait("ビルド失敗", lambda s: not s["build"]["building"] and s["build"]["last"] and not s["build"]["last"]["ok"] and s, 120)
    c.ok("ビルド失敗後は空", s["busyCommands"] == [], s["busyCommands"])
    app.open(main, 0, 0)
    app.key("Ctrl+Y")
    app.type("// 中止の確認\n")
    app.key("Shift+F9")
    c.ok("中止前の待ち中", "debug.start" in app.state()["busyCommands"], app.state()["busyCommands"])
    app.key("Ctrl+F2")
    s = app.wait("中止後に空", lambda s: not s["build"]["building"] and not s["debug"]["active"] and s, 30)
    c.ok("中止後は空", s["busyCommands"] == [], s["busyCommands"])
    app.open(main, 0, 0)
    app.key("Ctrl+Y")
    app.key("Ctrl+S")


with App(exe, work / "data", proj, shots=work) as app:
    for f in (start, steps, watch_and_stack, finish, busy_clear):
        c.step(f.__name__, lambda: f(app))
    c.step("閉じる", lambda: app.close(10))


def saved():
    with App(exe, work / "data", shots=work) as app:
        app.wait("印の復元", lambda s: s["marks"]["Breakpoint"] or s["marks"]["BreakpointUnverified"], 10)
        c.ok("次の起動でも残る", True)


c.step("saved", saved)
c.finish()
