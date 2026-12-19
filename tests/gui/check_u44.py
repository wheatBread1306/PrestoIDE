"""U44: プラグインがつける行の背景色 (presto_setDecorations と同じ道)。付く・置き換わる・消える、編集で行が動く、
10 色を超えたらまとめる、所有者が重なったら後の方が勝つ、不正な指定は断る、右端の帯に出る、タブを替えても残る。
プラグインの代わりに、テスト用の操作 plugin / decorate で所有者を名乗って呼ぶ。
python tests/gui/check_u44.py --dir build
"""
from guilib import App, Checker, capture, make_project, setup

exe, work = setup("u44")
c = Checker()
proj = make_project(work / "proj")
main_cpp = proj / "src/main.cpp"
other_cpp = next(p for p in sorted((proj / "src").glob("*")) if p.is_file() and p != main_cpp)


def decorate(app, owner, file, lines):
    return app.ask("plugin", action="decorate", owner=owner, file=str(file), lines=lines)


def bg(app):
    return {b["line"]: b["rgb"] for b in app.state()["backgrounds"]}


with App(exe, work / "data", arg=str(proj)) as app:
    def basic():
        app.open(main_cpp, 0, 0)
        r = decorate(app, "vtune", main_cpp, [{"line": 2, "color": "#FF0000"}, {"line": 4, "color": "#00FF00"}])
        c.ok("2 件付く", r["lines"] == 2, r)
        c.ok("行は 1 始まりで渡し、0 始まりで付く", bg(app) == {1: 0xFF0000, 3: 0x00FF00}, bg(app))
        c.ok("右端の帯に出る", app.state()["overview"]["backgrounds"] == 2, app.state()["overview"])
        decorate(app, "vtune", main_cpp, [{"line": 6, "color": "#0000FF"}])
        c.ok("置き換わる", bg(app) == {5: 0x0000FF}, bg(app))
        decorate(app, "vtune", main_cpp, [])
        c.ok("空で消える", bg(app) == {}, bg(app))
        c.ok("帯からも消える", app.state()["overview"]["backgrounds"] == 0)

    def follows_edits():
        decorate(app, "vtune", main_cpp, [{"line": 3, "color": "#FF0000"}])
        app.ask("caret", line=0, col=0)
        app.key("Enter")
        app.wait("1 行ずれる", lambda st: {b["line"] for b in st["backgrounds"]} == {3} and st)
        c.ok("先頭に 1 行足すと、背景も 1 行下がる", True)
        app.key("Ctrl+Z")
        app.wait("戻る", lambda st: {b["line"] for b in st["backgrounds"]} == {2} and st)
        c.ok("元に戻すと、背景も戻る", True)
        decorate(app, "vtune", main_cpp, [])

    def merge_colors():
        n = 20  # main.cpp は 22 行。範囲外の行は付かない
        lines = [{"line": i + 1, "color": "#%02X0000" % (i * 12)} for i in range(n)]  # 20 色
        try:
            decorate(app, "vtune", main_cpp, lines)
            got = bg(app)
            c.ok("20 行とも付く", sorted(got) == list(range(n)), sorted(got))
            c.ok("色は 10 色までにまとまる", len(set(got.values())) <= 10, len(set(got.values())))
            c.ok("まとめても、赤の濃さの順は保たれる", all(got[i] >> 16 <= got[i + 1] >> 16 for i in range(n - 1)), got)
            decorate(app, "vtune", main_cpp, [{"line": 1, "color": "#FF0000"}, {"line": 9999, "color": "#00FF00"}])
            c.ok("範囲外の行は付かない", bg(app) == {0: 0xFF0000}, bg(app))
        finally:
            decorate(app, "vtune", main_cpp, [])

    def owners():
        decorate(app, "first", main_cpp, [{"line": 1, "color": "#111111"}, {"line": 2, "color": "#222222"}])
        decorate(app, "second", main_cpp, [{"line": 2, "color": "#AAAAAA"}, {"line": 3, "color": "#333333"}])
        c.ok("重なった行は、あとの所有者が勝つ", bg(app) == {0: 0x111111, 1: 0xAAAAAA, 2: 0x333333}, bg(app))
        app.ask("plugin", action="undecorate", owner="second")
        c.ok("所有者を消すと、もう一方の分が残る", bg(app) == {0: 0x111111, 1: 0x222222}, bg(app))
        app.ask("plugin", action="undecorate", owner="first")
        c.ok("全部消える", bg(app) == {})

    def bad_input():
        for name, lines in {"色が不正": [{"line": 1, "color": "red"}], "行が 0": [{"line": 0, "color": "#000000"}], "配列でない": {"line": 1}}.items():
            try:
                decorate(app, "vtune", main_cpp, lines)
                c.ok(f"断る: {name}", False)
            except RuntimeError as e:
                c.ok(f"断る: {name}", True, str(e))
        c.ok("断った分は付かない", bg(app) == {})

    def other_files():
        decorate(app, "vtune", other_cpp, [{"line": 1, "color": "#FF00FF"}])
        c.ok("開いていない別のファイルの分は、いま見ている文書に出ない", bg(app) == {}, bg(app))
        app.open(other_cpp, 0, 0)
        app.wait("開いたら付く", lambda st: {b["line"] for b in st["backgrounds"]} == {0} and st)
        c.ok("開いた文書に、付いていた装飾が反映される", True)
        app.open(main_cpp, 0, 0)
        c.ok("タブを替えると、そちらの文書の分に変わる", bg(app) == {}, bg(app))
        app.open(other_cpp, 0, 0)
        app.wait("戻ると残っている", lambda st: {b["line"] for b in st["backgrounds"]} == {0} and st)
        c.ok("戻ると色が残っている", bg(app) == {0: 0xFF00FF}, bg(app))
        app.ask("plugin", action="undecorate", owner="vtune")

    def margins_are_dark():
        # 行の背景やマーカーの番号を増やしたとき、Scintilla が折りたたみ用に予約している 25〜31 番を使うと、
        # ブレークポイントの列と変更マーカーの列が白く塗られる。左端の列に白い画素がないことを確かめる
        app.open(main_cpp, 0, 0)
        hwnd = app.state()["groups"][0]["sciHwnd"]
        w, h, px = capture(hwnd)
        y = h // 2
        brightest = max(max(px[(y * w + x) * 4:(y * w + x) * 4 + 3]) for x in range(0, min(70, w)))
        c.ok("ブレークポイントと変更マーカーの列が白くない", brightest < 200, brightest)

    c.step("margins_are_dark", margins_are_dark)
    c.step("basic", basic)
    c.step("follows_edits", follows_edits)
    c.step("merge_colors", merge_colors)
    c.step("owners", owners)
    c.step("bad_input", bad_input)
    c.step("other_files", other_files)
    c.step("閉じる", lambda: app.close(10))

c.finish()
