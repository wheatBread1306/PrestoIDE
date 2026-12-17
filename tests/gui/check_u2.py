"""U2: clangd、補完、問題、修正。  python tests/gui/check_u2.py --dir build-u2"""
import json
import os
import signal
from pathlib import Path

from guilib import App, Checker, line_of, make_project, setup

exe, work = setup("u2")
c = Checker()
proj = make_project(work / "proj 日本")
(proj / ".clang-tidy").write_text("Checks: 'modernize-use-nullptr'\n", "utf-8")  # clangd の既定には入っていない
main, header, shape = proj / "src/main.cpp", proj / "src/shape.h", proj / "src/shape.cpp"


def at(app, needle, offset=0):
    """needle の先頭 + offset バイトへカーソル。行 (0 始まり) を返す。"""
    text = app.text()
    line = line_of(text, needle)
    app.ask("caret", line=line, col=len(text.splitlines()[line].split(needle)[0].encode()) + offset)
    return line


def problems(s, word):
    return [p for p in s["code"]["problems"] if word in p["message"] + p["code"]]


def ready(app):
    app.open(main, 0, 0)
    s = app.wait("clangd が動く", lambda s: s["code"]["running"] and s["code"]["analyzed"] and s, 120)
    c.ok("エラーなし", not [p for p in s["code"]["problems"] if p["severity"] == 1], s["code"]["problems"])
    app.shot("colors")


def diagnostics(app):
    line = at(app, "int sum = 0;")
    app.type("undefined_name();\n")
    p = app.wait("エラーが出る", lambda s: problems(s, "undefined_name"), 30)
    c.ok("問題の行", p[0]["line"] == line + 1 and Path(p[0]["file"]) == main, p[0])
    c.ok("波線", any(q["line"] == line for q in app.state()["squiggles"]))
    app.key("Alt+6")
    app.shot("problems")
    c.ok("パネルの件数", any(x["id"] == "problems" and x["badge"] not in ("", "0") for x in app.state()["panels"]))
    app.ask("caret", line=0, col=0)
    app.key("F2")
    s = app.state()
    c.ok("F2 で次の問題と説明", s["caret"]["line"] == line and s["tip"] != "")
    app.key("Ctrl+Y")
    app.wait("直すと消える", lambda s: not problems(s, "undefined_name"), 30)
    c.ok("直すと消える", True)


def completion(app):
    def items(s):
        return s["code"]["completion"] and s["code"]["completion"]["items"]

    at(app, "std::string name", len('std::string name = "日本語";'.encode()))
    app.type("\nvalues.")
    got = app.wait("補完が出る", items, 20)
    c.ok("メンバの候補", any("push_back" in i for i in got), len(got))
    app.type("pu")
    got = app.wait("絞り込み", items, 5)
    c.ok("絞り込み", "push_back" in got[0], got[:3])
    app.shot("completion")
    for hwnd, _ in app.windows():
        if hwnd != app.hwnd:
            app.shot("completion_window", hwnd)
    app.key("Enter")
    c.ok("確定", "values.push_back" in app.text() and app.state()["code"]["completion"] is None)
    app.type("(")
    app.wait("引数の説明", lambda s: s["tip"], 20)
    app.shot("signature")
    app.type("4);")
    c.ok("文が正しい", "    values.push_back(4);\n" in app.text())


def navigation(app):
    at(app, "area(Shape", 1)
    app.key("Ctrl+Q")
    c.ok("説明", "area" in app.wait("説明", lambda s: s["tip"], 20))
    app.shot("hover")
    app.key("Ctrl+B")
    app.wait("定義へ", lambda s: s["active"] and Path(s["active"]) in (shape, header), 20)
    app.key("Ctrl+Alt+Left")
    app.wait("戻る", lambda s: Path(s["active"]) == main, 5)
    app.open(shape, 0, 0)
    app.key("F10")
    app.wait("ヘッダへ", lambda s: Path(s["active"]) == header, 20)
    c.ok("移動", True)


def quick_fix(app):
    app.open(main, 0, 0)
    at(app, "int result")
    app.type("int* p = NULL; (void)p;\n")
    app.key("Ctrl+S")
    app.wait("clang-tidy の警告", lambda s: problems(s, "nullptr"), 60)
    app.shot("tidy")
    at(app, "NULL", 1)
    app.key("Alt+Enter")
    app.wait("修正の候補", lambda s: s["pick"] and s["pick"]["visible"], 20)
    app.shot("fix")
    app.key("Enter")
    app.wait("修正される", lambda s: "int* p = nullptr;" in app.text(), 10)
    app.key("Ctrl+Z")
    c.ok("1 回で戻る", "int* p = NULL;" in app.text())


def restart(app):
    pids = app.children("clangd.exe")
    c.ok("clangd は 1 つ", len(pids) == 1, pids)
    os.kill(pids[0], signal.SIGTERM)  # 自分が起動したアプリの子だけ
    app.wait("自動で再起動", lambda s: s["code"]["running"] and app.children("clangd.exe") not in ([], pids), 30)
    at(app, "int result")
    app.type("after_restart();\n")
    app.wait("再起動後もエラーが出る", lambda s: problems(s, "after_restart"), 60)
    c.ok("再起動", True)


def stall(app):
    for _ in range(3):
        at(app, "int result")
        app.type("int q = 1;\n")
        ms = app.max_stall_ms(1)
        c.ok("解析中も返事が速い", ms < 60, f"{ms:.0f}ms")


def type_hints(app):
    app.open(main, 0, 0)
    at(app, "return 0;")
    app.type("auto num = 42;\n"
             "/* 日本語 */ auto jp = num;\n"
             "auto fn = [](int x)\n"
             "{ return x + 1; };\n"
             "(void)jp; (void)fn;\n")
    text = app.text()
    num_line = line_of(text, "auto num = 42;")
    jp_line = line_of(text, "/* 日本語 */ auto jp = num;")
    lam_line = line_of(text, "auto fn = [](int x)")

    def find_hint(s, line):
        return next((h for h in s["hints"] if h["line"] == line and "int" in h["text"]), None)

    s = app.wait("型ヒントが出る", lambda s: find_hint(s, num_line) and find_hint(s, jp_line) and find_hint(s, lam_line) and s, 30)
    h_num = find_hint(s, num_line)
    h_jp = find_hint(s, jp_line)
    h_lam = find_hint(s, lam_line)
    c.ok("auto の型ヒント", h_num is not None, h_num)
    c.ok("日本語を含む行のヒント", h_jp is not None and h_jp["col"] == len(text.splitlines()[jp_line].split(" =")[0].encode()), h_jp)
    eol_col = len(text.splitlines()[lam_line].encode())
    c.ok("行末のラムダ戻り値ヒント", h_lam is not None and h_lam["col"] == eol_col, (h_lam, eol_col))
    c.ok("本文に混ざらない", ": int" not in app.text() and "-> int" not in app.text())

    # 座標とカーソル位置
    p_before = app.ask("point", line=h_num["line"], col=h_num["col"] - 1)
    p_at = app.ask("point", line=h_num["line"], col=h_num["col"])
    p_after = app.ask("point", line=h_num["line"], col=h_num["col"] + 1)
    char_w = p_at["x"] - p_before["x"]
    c.ok("位置 p のカーソル座標は直前の文字のすぐ右", char_w > 0 and (p_after["x"] - p_at["x"]) > char_w * 2, (p_before, p_at, p_after))

    hit_before = app.ask("posFromPoint", x=p_before["x"] + 1, y=p_before["y"] + 4)
    hit_hint = app.ask("posFromPoint", x=p_at["x"] + 6, y=p_at["y"] + 4)
    hit_after = app.ask("posFromPoint", x=p_after["x"] + 1, y=p_after["y"] + 4)
    c.ok("ヒントの直前は p-1", hit_before["line"] == h_num["line"] and hit_before["col"] == h_num["col"] - 1, hit_before)
    c.ok("ヒントの上は p", hit_hint["line"] == h_num["line"] and hit_hint["col"] == h_num["col"], hit_hint)
    c.ok("ヒントの後ろは p+1 以降", hit_after["line"] == h_num["line"] and hit_after["col"] >= h_num["col"] + 1, hit_after)

    p_eol = app.ask("point", line=h_lam["line"], col=h_lam["col"])
    hit_eol = app.ask("posFromPoint", x=p_eol["x"] + 8, y=p_eol["y"] + 4)
    c.ok("行末ヒントの上は行末位置", hit_eol["closeLine"] == h_lam["line"] and hit_eol["closeCol"] == h_lam["col"], hit_eol)

    app.ask("caret", line=h_num["line"], col=h_num["col"])
    app.shot("hints")

    app.command("view.typeHints")
    s_off = app.state()
    c.ok("切り替えで消える", not s_off["hintsVisible"] and not s_off["hints"], s_off["hints"])
    saved = json.loads((work / "data/state.json").read_text("utf-8"))
    c.ok("state.json に保存される", saved.get("typeHints") is False, saved)
    app.shot("hints_off")
    app.command("view.typeHints")
    s_on = app.state()
    c.ok("もう一度で戻る", s_on["hintsVisible"] and bool(s_on["hints"]), len(s_on["hints"]))


with App(exe, work / "data", proj, shots=work) as app:
    for f in (ready, diagnostics, completion, navigation, quick_fix, type_hints, restart, stall):
        c.step(f.__name__, lambda: f(app))
c.finish()
