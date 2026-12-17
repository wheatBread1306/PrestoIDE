"""U16: ターミナルの 1 タブ集約と右端のターミナル一覧。
python tests/gui/check_u16.py --dir build-dev
"""
from guilib import App, Checker, make_project, setup, user32

WM_MOUSEMOVE = 0x0200
WM_LBUTTONDOWN = 0x0201
WM_LBUTTONUP = 0x0202
WM_MBUTTONDOWN = 0x0207
WM_MBUTTONUP = 0x0208
MK_LBUTTON = 0x0001
MK_MBUTTON = 0x0010


def lparam_xy(x, y):
    return ((int(y) & 0xFFFF) << 16) | (int(x) & 0xFFFF)


def post_click(hwnd, x, y):
    lp = lparam_xy(x, y)
    user32.PostMessageW(hwnd, WM_MOUSEMOVE, 0, lp)
    user32.PostMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, lp)
    user32.PostMessageW(hwnd, WM_LBUTTONUP, 0, lp)


def post_middle_click(hwnd, x, y):
    lp = lparam_xy(x, y)
    user32.PostMessageW(hwnd, WM_MOUSEMOVE, 0, lp)
    user32.PostMessageW(hwnd, WM_MBUTTONDOWN, MK_MBUTTON, lp)
    user32.PostMessageW(hwnd, WM_MBUTTONUP, 0, lp)


def terminal_tabs(s):
    return [p for p in s["panels"] if p["id"].startswith("terminal")]


exe, work = setup("u16")
c = Checker()
proj = make_project(work / "proj")
main = proj / "src/main.cpp"


def test_list_and_switch(app):
    app.open(main, 0, 0)
    app.wait("編集画面", lambda s: s["active"] and s, 5)

    # 1 つ目のターミナルを開く -> 一覧は出ない、タブは 1 つ、バッジは空
    app.key("Alt+F12")
    s = app.wait("1 つ目のターミナル開始",
                 lambda s: s["panel"] == "terminal" and len(s["build"]["terminals"]) == 1
                 and s["build"]["terminals"][0]["text"].strip() and s, 20)
    tabs = terminal_tabs(s)
    ui = s["build"]["terminal"]
    c.ok("ターミナルタブは 1 つで id は terminal", len(tabs) == 1 and tabs[0]["id"] == "terminal", tabs)
    c.ok("1 つのときはバッジなし・一覧非表示", tabs[0]["badge"] == "" and not ui["listVisible"], (tabs[0], ui))
    c.ok("1 つ目が前面", ui["active"] == s["build"]["terminals"][0]["id"], ui)
    app.shot("terminal_single")

    # 2 つ目を増やす -> タブは 1 つのまま、バッジは "2"、右に一覧が出る
    app.command("terminal.new")
    s = app.wait("2 つ目が増えて一覧が出る",
                 lambda s: len(s["build"]["terminals"]) == 2 and s["build"]["terminal"]["listVisible"]
                 and s["build"]["terminals"][1]["text"].strip() and s, 20)
    tabs = terminal_tabs(s)
    ui = s["build"]["terminal"]
    first_id = s["build"]["terminals"][0]["id"]
    second_id = s["build"]["terminals"][1]["id"]
    c.ok("2 つになってもタブは 1 つのまま", len(tabs) == 1 and tabs[0]["id"] == "terminal", tabs)
    c.ok("2 つのときはバッジが 2・一覧が表示される", tabs[0]["badge"] == "2" and ui["listVisible"], (tabs[0], ui))
    c.ok("新しく作った 2 つ目が前面", ui["active"] == second_id, ui)
    c.ok("一覧の行が 2 つあり hwnd が有効", ui["hwnd"] > 0 and len(ui["rows"]) == 2, ui)
    app.shot("terminal_list_two")

    # 一覧の 1 行目をクリック -> 1 つ目に切り替わり、フォーカスもターミナルへ
    row0 = ui["rows"][0]
    post_click(ui["hwnd"], row0["x"], row0["y"])
    s = app.wait("一覧クリックで 1 つ目へ切替", lambda s: s["build"]["terminal"]["active"] == first_id and s, 5)
    c.ok("1 つ目に切り替わりフォーカスもターミナル", s["build"]["terminal"]["active"] == first_id and s["focus"] == "terminal",
         (s["build"]["terminal"]["active"], s["focus"]))
    app.shot("terminal_list_switched")

    # 2 行目の × をクリック -> 2 つ目が閉じて一覧が消える
    row1 = s["build"]["terminal"]["rows"][1]
    post_click(s["build"]["terminal"]["hwnd"], row1["closeX"], row1["closeY"])
    s = app.wait("× で閉じて一覧が消える",
                 lambda s: len(s["build"]["terminals"]) == 1 and not s["build"]["terminal"]["listVisible"] and s, 10)
    tabs = terminal_tabs(s)
    c.ok("1 つに戻ると一覧が消えバッジも消える",
         not s["build"]["terminal"]["listVisible"] and tabs[0]["badge"] == "" and s["build"]["terminal"]["active"] == first_id,
         (tabs[0], s["build"]["terminal"]))


def test_middle_click_and_kill_paths(app):
    # もう一度増やして中クリックで閉じる
    app.command("terminal.new")
    s = app.wait("中クリック用に 2 つ目を追加",
                 lambda s: len(s["build"]["terminals"]) == 2 and s["build"]["terminal"]["listVisible"] and s, 15)
    ui = s["build"]["terminal"]
    row1 = ui["rows"][1]
    post_middle_click(ui["hwnd"], row1["x"], row1["y"])
    s = app.wait("中クリックで閉じる",
                 lambda s: len(s["build"]["terminals"]) == 1 and not s["build"]["terminal"]["listVisible"] and s, 10)
    c.ok("中クリックで閉じて一覧が消える", len(s["build"]["terminals"]) == 1 and not s["build"]["terminal"]["listVisible"])

    # もう 1 つ増やして「…」メニューの「ターミナルの強制終了」で前面を閉じる
    app.command("terminal.new")
    s = app.wait("…メニュー用に 2 つ目を追加",
                 lambda s: len(s["build"]["terminals"]) == 2 and s["build"]["terminal"]["listVisible"] and s, 15)
    active_before = s["build"]["terminal"]["active"]
    menu = app.ask("panelMenu")
    c.ok("…メニューにターミナルの強制終了がある",
         any(i["text"] == "ターミナルの強制終了" and i["enabled"] for i in menu["items"]), menu)
    app.ask("panelMenu", run="ターミナルの強制終了")
    s = app.wait("…メニューから前面を強制終了",
                 lambda s: len(s["build"]["terminals"]) == 1 and s["build"]["terminal"]["active"] != active_before and s, 10)
    c.ok("…メニューの強制終了で前面が閉じて一覧が消える",
         len(s["build"]["terminals"]) == 1 and not s["build"]["terminal"]["listVisible"])

    # 最後の 1 つを Ctrl+F4 で閉じるとパネルも閉じる
    app.key("Ctrl+F4")
    s = app.wait("Ctrl+F4 で最後を閉じるとパネルが閉じる",
                 lambda s: len(s["build"]["terminals"]) == 0 and s["panel"] == "" and s, 10)
    c.ok("最後を閉じるとパネルが閉じ、タブは残る", s["panel"] == "" and len(terminal_tabs(s)) == 1, (s["panel"], s["panels"]))


with App(exe, work / "data", proj, shots=work) as app:
    c.step("list_and_switch", lambda: test_list_and_switch(app))
    c.step("middle_click_and_kill_paths", lambda: test_middle_click_and_kill_paths(app))

c.finish()
