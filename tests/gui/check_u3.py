"""U3: 構成、ビルド、実行、ターミナル、足りないもの。  python tests/gui/check_u3.py --dir build-u3"""
from guilib import App, Checker, line_of, make_project, setup

exe, work = setup("u3")
c = Checker()
proj = make_project(work / "proj 日本")
main = proj / "src/main.cpp"


def configure(app):
    app.open(main, 0, 0)
    ms = app.max_stall_ms(3)
    c.ok("構成中も返事が速い", ms < 60, f"{ms:.0f}ms")
    s = app.wait("構成", lambda s: s["build"]["state"] in ("ready", "failed") and s, 120)
    c.ok("構成に成功", s["build"]["state"] == "ready", s["problems"])
    c.ok("構成とターゲット", set(s["config"]["items"]) in (
        {"debug", "release", "relwithdebinfo"},
        {"debug", "release", "relwithdebinfo", "clang-debug", "clang-release", "clang-relwithdebinfo"},
    ) and "hello" in s["target"]["items"], s["config"]["items"])
    c.ok("実行できるものが選ばれる", s["target"]["selected"] == "hello")
    c.ok("フォーカスは編集のまま", s["focus"] == "editor")
    c.ok("CMake タブに出力がある", "── 構成" in s["build"]["cmake"] and "Configuring done" in s["build"]["cmake"], s["build"]["cmake"][:200])
    c.ok("ビルドの出力には構成が混ざらない", s["build"]["output"] == "", s["build"]["output"][:200])
    app.command("panel.cmake")
    c.ok("CMake パネルが開く", app.state()["panel"] == "cmake")
    app.shot("cmake")
    app.key("Esc")


def run(app):
    app.key("Shift+F10")
    busy = app.state()["busyCommands"]
    c.ok("実行の待ち中", "build.run" in busy, busy)
    app.shot("run_busy")
    text = app.wait("実行", lambda s: "18 10" in s["build"]["run"]["text"] and s["build"]["run"]["text"], 120)
    c.ok("実行の出力 (日本語)", "日本語 18 10" in text, text[-200:])
    app.wait("終了の表示", lambda s: not s["build"]["run"]["running"] and "終了コード 0" in s["build"]["run"]["text"], 10)
    c.ok("実行後は待ち中でない", app.state()["busyCommands"] == [], app.state()["busyCommands"])
    c.ok("実行パネル", app.state()["panel"] == "run")
    app.shot("run")


def build_error(app):
    app.open(main, line_of(app.text(), "int sum = 0;"), 0)
    app.type("broken_call();\n")
    app.key("Ctrl+F9")
    c.ok("ビルドだけなら待ち中でない", app.state()["busyCommands"] == [], app.state()["busyCommands"])
    s = app.wait("ビルドの失敗", lambda s: s["build"]["last"] and not s["build"]["last"]["ok"] and s, 120)
    c.ok("自動で保存", "broken_call" in main.read_text("utf-8"))
    c.ok("エラーの数", s["build"]["last"]["errors"] >= 1)
    c.ok("ビルドパネルが開き、フォーカスは編集", s["panel"] == "build" and s["focus"] == "editor")
    c.ok("出力", "broken_call" in s["build"]["output"])
    app.shot("build_error")
    app.ask("caret", line=0, col=0)
    app.ask("build", openLine="broken_call")  # 出力の、その文字を含む最初の場所つきの行をダブルクリックしたのと同じ
    c.ok("出力から飛ぶ", app.state()["caret"]["line"] == line_of(app.text(), "broken_call"))
    app.key("Shift+F10")
    c.ok("実行の失敗前も待ち中", "build.run" in app.state()["busyCommands"], app.state()["busyCommands"])
    s = app.wait("実行のビルド失敗", lambda s: not s["build"]["building"] and s, 120)
    c.ok("ビルド失敗後は空", s["busyCommands"] == [], s["busyCommands"])
    app.key("Ctrl+Y")
    app.key("Ctrl+F9")
    app.wait("直すと成功", lambda s: s["build"]["last"]["ok"] and not s["build"]["building"], 120)
    s = app.state()
    c.ok("直すと成功", True)
    c.ok("ビルドしても CMake の出力は消えない", "── 構成" in s["build"]["cmake"] and "Configuring done" in s["build"]["cmake"], s["build"]["cmake"][:200])
    c.ok("ビルドの出力はビルドだけ", "── 構成" not in s["build"]["output"], s["build"]["output"][:200])


def configs(app):
    app.ask("choose", combo="config", id="release")
    s = app.wait("Release", lambda s: s["config"]["selected"] == "release" and "構成 Release" in s["build"]["cmake"] and s["build"]["state"] == "ready" and s, 120)
    c.ok("構成切替で CMake の出力も替わる", "Release" in s["build"]["cmake"], s["build"]["cmake"][:200])
    app.key("Shift+F10")
    app.wait("Release で実行", lambda s: s["build"]["run"]["text"].count("18 10") >= 2 and not s["build"]["run"]["running"], 120)
    app.key("Alt+Shift+F10")
    v = app.wait("ターゲットの選択", lambda s: s["pick"], 5)["visible"]
    c.ok("ターゲットの一覧", any("hello" in x for x in v), v)
    app.key("Esc")


def terminal(app):
    def text(s, i=0):
        return s["build"]["terminals"][i]["text"]

    app.key("Alt+F12")
    app.wait("ターミナル", lambda s: s["build"]["terminals"] and text(s).strip(), 30)
    c.ok("フォーカス", app.state()["focus"] == "terminal")
    app.type("echo ('ab' + '日本'); cmake --version; (Get-Location).Path\n")
    app.wait("シェル", lambda s: all(x in text(s).replace("\n", "") for x in ("ab日本", "cmake version", proj.name)), 30)
    app.shot("terminal")
    app.command("terminal.new")
    app.wait("2 枚目", lambda s: len(s["build"]["terminals"]) == 2, 10)
    app.key("Alt+F12")
    c.ok("もう一度で編集へ", app.state()["focus"] == "editor")
    app.key("Alt+F12")
    tabs = len(app.state()["tabs"])
    app.key("Ctrl+F4")
    app.wait("ターミナルを閉じる", lambda s: len(s["build"]["terminals"]) == 1, 10)
    c.ok("編集のタブは閉じない", len(app.state()["tabs"]) == tabs)
    app.key("Shift+Esc")
    c.ok("パネルを閉じる", app.state()["panel"] == "" and app.state()["focus"] == "editor")


def stop(app):
    app.open(main, line_of(app.text(), "int result"), 0)
    app.type("for (;;) {}\n")
    app.key("Shift+F10")
    c.ok("中止前は待ち中", "build.run" in app.state()["busyCommands"], app.state()["busyCommands"])
    app.key("Ctrl+F2")
    s = app.wait("ビルド中止", lambda s: not s["build"]["building"] and not s["build"]["run"]["running"] and s, 30)
    c.ok("中止後は空", s["busyCommands"] == [], s["busyCommands"])
    app.key("Shift+F10")
    app.wait("動き続ける", lambda s: s["build"]["run"]["running"], 120)
    c.ok("起動後は空", app.state()["busyCommands"] == [], app.state()["busyCommands"])
    app.key("Ctrl+F2")
    app.wait("止まる", lambda s: not s["build"]["run"]["running"], 10)
    c.ok("止まる", True)


with App(exe, work / "data", proj, shots=work) as app:
    for f in (configure, run, build_error, configs, terminal, stop):
        c.step(f.__name__, lambda: f(app))
    c.step("閉じる", lambda: app.close(10))


def reopen():
    with App(exe, work / "data", proj, shots=work) as app:
        s = app.wait("前回の結果で Ready",
                     lambda s: s["build"]["state"] == "ready" and "前回の結果" in s["build"]["cmake"] and "── 構成" in s["build"]["cmake"] and s, 30)
        c.ok("前回の結果の行と前回の出力が出る",
             "前回の結果を使っています。CMake は動かしていません" in s["build"]["cmake"] and "Configuring done" in s["build"]["cmake"],
             s["build"]["cmake"][:300])
        app.command("panel.cmake")
        app.shot("cmake_reused")


c.step("reopen", reopen)


def broken():
    bad = make_project(work / "bad", broken=True)
    with App(exe, work / "data-bad", bad, shots=work) as app:
        app.open(bad / "src/main.cpp", 0, 0)
        s = app.wait("失敗の画面", lambda s: s["problems"] and s, 120)
        p = s["problems"][0]
        c.ok("題、調べたこと、直し方", all(p[k].strip() for k in ("title", "detail", "fix")), p)
        c.ok("編集を邪魔しない", s["focus"] == "editor" and s["panel"] == "cmake" and len(s["notices"]) == 1)
        c.ok("CMake に失敗の出力", "NoSuchPackage" in s["build"]["cmake"], s["build"]["cmake"][-300:])
        app.shot("problem")
        app.type("// まだ書ける\n")
        c.ok("失敗しても書ける", app.text().startswith("// まだ書ける"))
        cm = bad / "CMakeLists.txt"
        cm.write_text(cm.read_text("utf-8").replace("find_package(NoSuchPackage REQUIRED)\n", ""), "utf-8")
        app.wait("直すと自動で成功", lambda s: s["build"]["state"] == "ready" and not s["problems"] and not s["notices"], 120)
        c.ok("直すと自動で成功", True)


c.step("broken", broken)
c.finish()
