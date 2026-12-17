"""U8: 画面の骨組み (左アイコン列、左パネル、ボトムの配置、ターミナルの初期タブと遅延起動)。
python tests/gui/check_u8.py --dir build-dev
"""
import time

from guilib import App, Checker, make_project, setup

exe, work = setup("u8")
c = Checker()
proj = make_project(work / "proj 日本")
main = proj / "src/main.cpp"


def bar_active(s):
    return {x["id"] for x in s["bar"] if x["active"]}


def has_tab(s, tab_id):
    return any(p["id"] == tab_id for p in s["panels"])


def layout_and_bar(app):
    app.open(main, 0, 0)
    app.wait("起動完了", lambda s: s["startupMs"] >= 0, 10)
    time.sleep(0.3)
    s = app.state()
    r = s["rects"]
    c.ok("初期状態: 左は files、ボトムは閉じ", s["left"] == "files" and s["panel"] == "")
    c.ok("アイコン列の並び", [x["id"] for x in s["bar"]] == ["files", "search", "git", "agents", "plugins", "problems", "debug", "terminal"], s["bar"])
    c.ok("アイコン列の目印", bar_active(s) == {"files"}, s["bar"])
    c.ok("アイコン列が上下に伸びる",
         r["bar"]["visible"] and r["bar"]["y"] == r["toolbar"]["y"] + r["toolbar"]["h"] and
         r["bar"]["y"] + r["bar"]["h"] == r["status"]["y"], r)
    c.ok("左パネルがアイコン列の右で上下に伸びる",
         r["left"]["visible"] and r["left"]["x"] == r["bar"]["x"] + r["bar"]["w"] and
         r["left"]["y"] == r["bar"]["y"] and r["left"]["y"] + r["left"]["h"] == r["status"]["y"], r)
    c.ok("ターミナルタブが最初からある", has_tab(s, "terminal"), s["panels"])
    c.ok("ボトムを開くまでシェルは始まらない", len(s["build"]["terminals"]) == 0, s["build"]["terminals"])
    app.shot("frame_initial")

    # ボトムを build タブで初めて開く -> 裏でシェルが 1 つ始まる
    app.key("Alt+0")
    s = app.wait("初回オープンでシェル開始", lambda s: s["panel"] == "build" and len(s["build"]["terminals"]) == 1 and s, 15)
    r = s["rects"]
    c.ok("ボトムの左端は左パネルの右",
         r["panel"]["visible"] and r["panel"]["x"] > r["left"]["x"] + r["left"]["w"] and r["panel"]["x"] == r["editor"]["x"], r)
    c.ok("ボトムが開いても左パネルは下まで伸びる", r["left"]["y"] + r["left"]["h"] == r["status"]["y"], r)
    c.ok("裏で始まったシェルが動作中", s["build"]["terminals"][0]["running"], s["build"]["terminals"])
    app.shot("frame_bottom")

    # アイコン列の切り替え
    app.ask("bar", id="search")
    s = app.state()
    c.ok("検索アイコンで左パネル切替", s["left"] == "search" and "search" in bar_active(s) and s["focus"] == "panel")
    app.shot("frame_search")
    app.ask("bar", id="search")
    s = app.state()
    c.ok("表示中の検索アイコンで左パネルを閉じる", s["left"] == "" and not s["rects"]["left"]["visible"] and
         s["rects"]["panel"]["x"] == s["rects"]["treeGrip"]["x"] + s["rects"]["treeGrip"]["w"], s["rects"])
    app.ask("bar", id="git")
    s = app.state()
    c.ok("git アイコンで左パネル切替", s["left"] == "git" and "git" in bar_active(s) and s["focus"] == "panel", (s["left"], s["bar"]))
    app.ask("bar", id="git")
    c.ok("表示中の git アイコンで左パネルを閉じる", app.state()["left"] == "")
    app.command("git.history")
    s = app.state()
    c.ok("ボトムの git が開いただけでは git アイコンを光らせない", s["panel"] == "git" and "git" not in bar_active(s), (s["panel"], s["bar"]))
    app.ask("bar", id="files")
    c.ok("ファイルアイコンで戻る", app.state()["left"] == "files")

    for icon, expected in (("problems", "problems"), ("debug", "debug")):
        app.ask("bar", id=icon)
        s = app.state()
        c.ok(f"{icon} アイコンでボトムを開く", s["panel"] == expected and icon in bar_active(s), (s["panel"], s["bar"]))
        app.ask("bar", id=icon)
        c.ok(f"{icon} アイコン再押しで閉じる", app.state()["panel"] == "")

    app.ask("bar", id="terminal")
    s = app.state()
    c.ok("terminal アイコンで開く", s["panel"] == "terminal" and "terminal" in bar_active(s), s["panel"])
    app.ask("bar", id="terminal")
    c.ok("terminal アイコン再押しで閉じる", app.state()["panel"] == "")

    # 最大化: 左パネルとボトムを隠し、アイコン列は残す
    app.key("Alt+0")
    app.key("Ctrl+Shift+F12")
    s = app.state()
    c.ok("最大化で左とボトムを隠しアイコン列は残す",
         s["left"] == "" and s["panel"] == "" and s["rects"]["bar"]["visible"] and
         not s["rects"]["left"]["visible"] and not s["rects"]["panel"]["visible"], s["rects"])
    app.key("Ctrl+Shift+F12")
    c.ok("最大化解除で戻る", app.state()["left"] == "files" and app.state()["panel"] == "build")


def terminal_lifecycle(app):
    app.key("Alt+F12")
    app.wait("ターミナルにフォーカス", lambda s: s["focus"] == "terminal" and len(s["build"]["terminals"]) == 1, 15)
    app.key("Ctrl+F4")
    s = app.wait("最後を閉じる", lambda s: len(s["build"]["terminals"]) == 0 and s["panel"] == "" and s, 10)
    c.ok("最後を閉じてもタブは残る", has_tab(s, "terminal"), s["panels"])
    app.key("Alt+F12")
    s = app.wait("もう一度選ぶと新しく始まる", lambda s: len(s["build"]["terminals"]) == 1 and s["build"]["terminals"][0]["running"] and s, 15)
    c.ok("新しくシェルが始まる", s["panel"] == "terminal" and s["focus"] == "terminal")
    app.command("terminal.new")
    app.wait("＋で増やせる", lambda s: len(s["build"]["terminals"]) == 2, 10)
    c.ok("2 枚目が増える", True)
    app.key("Ctrl+F4")
    app.wait("2 枚目を閉じる", lambda s: len(s["build"]["terminals"]) == 1, 10)
    app.key("Ctrl+F4")
    s = app.wait("最後も閉じる", lambda s: len(s["build"]["terminals"]) == 0 and s, 10)
    c.ok("2 枚閉じた後もタブが残る", has_tab(s, "terminal"), s["panels"])


with App(exe, work / "data", proj, shots=work) as app:
    for f in (layout_and_bar, terminal_lifecycle):
        c.step(f.__name__, lambda: f(app))

    def prepare_restore():
        app.ask("bar", id="search")
        app.key("Alt+0")
        c.ok("閉じる", app.close() == 0)

    c.step("prepare_restore", prepare_restore)


def restore_and_welcome():
    with App(exe, work / "data", shots=work) as app:
        s = app.wait("復元と遅延シェル開始", lambda s: s["left"] == "search" and s["panel"] == "build" and len(s["build"]["terminals"]) == 1 and s, 20)
        c.ok("左パネルとボトムの復元・シェル自動開始", s["build"]["terminals"][0]["running"])
    with App(exe, work / "data-empty", shots=work) as app:
        s = app.state()
        c.ok("Welcome ではアイコン列を出さない", s["welcome"] is True and not s["rects"]["bar"]["visible"] and s["left"] == "")


c.step("restore_and_welcome", restore_and_welcome)
c.finish()
