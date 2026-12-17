"""U13: エディターグループ (分割・同じファイルの複数表示・移動・閉じる・ツールタブ並置・セッション復元)。
python tests/gui/check_u13.py --dir build-dev
"""
import time
from pathlib import Path

from guilib import App, Checker, make_project, setup

exe, work = setup("u13")
c = Checker()
proj = make_project(work / "proj")
main_cpp = proj / "src/main.cpp"
shape_h = proj / "src/shape.h"
shape_cpp = proj / "src/shape.cpp"
readme = proj / "README.md"
readme.write_text("# タイトル\n\nテスト本文です。\n", "utf-8", newline="\n")


def same(a, b):
    return a is not None and a != "" and Path(a) == Path(b)


def group_of(s, predicate):
    return next((g for g in s["groups"] if predicate(g)), None)


def check_split_and_shared_doc(app):
    # 1. 分割と複数グループ表示
    app.open(main_cpp, 0, 0)
    s = app.state()
    c.ok("初期状態は 1 グループ", len(s["groups"]) == 1, len(s["groups"]))

    app.key("Ctrl+\\")
    s = app.wait("Ctrl+\\ で右に分割", lambda st: len(st["groups"]) == 2 and st, 5)
    g0, g1 = s["groups"][0], s["groups"][1]
    c.ok("2 グループが左右に並ぶ", g0["rect"][0] < g1["rect"][0] and g0["rect"][2] > 100 and g1["rect"][2] > 100,
         (g0["rect"], g1["rect"]))
    c.ok("同じファイルが両グループにある",
         any(same(t.get("path"), main_cpp) for t in g0["tabs"]) and
         any(same(t.get("path"), main_cpp) for t in g1["tabs"]),
         s["groups"])
    c.ok("右グループがフォーカス中", g1["focused"] and not g0["focused"])

    # 2. 片方で編集するともう片方にも反映され、version が 1 文字で 1 だけ増える
    v_before = s["version"]
    text_before = app.text()
    app.type("X")
    s = app.state()
    c.ok("version が二重に進まない", s["version"] == v_before + 1, (v_before, s["version"]))
    c.ok("テキストが更新された", app.text() == "X" + text_before)

    # 左グループへフォーカスを移して、同じ内容が見えていることを確認
    app.command("editor.focusNextGroup")
    s = app.wait("左グループへフォーカス", lambda st: st["groups"][0]["focused"] and st, 5)
    c.ok("左グループでも同じ内容が見える", app.text() == "X" + text_before)
    c.ok("両方のタブが dirty", all(t["dirty"] for g in s["groups"] for t in g["tabs"] if t["kind"] == "file"))

    # 3. 片方だけ閉じても未保存確認は出ず、文書は残る
    app.key("Ctrl+F4")
    s = app.wait("片方を閉じると 1 グループに戻る", lambda st: len(st["groups"]) == 1 and st, 5)
    c.ok("片方閉じても確認ダイアログは出ない", s["dialog"] is None)
    c.ok("もう片方に文書が残る", same(s["active"], main_cpp) and app.text() == "X" + text_before)

    # 片方を閉じた直後の編集でも代表通知が切り替わり version が 1 だけ進む
    v_after_close = s["version"]
    app.type("Y")
    s = app.state()
    c.ok("片方を閉じた直後の編集でも version が 1 進む", s["version"] == v_after_close + 1, (v_after_close, s["version"]))

    # 最後のタブを閉じようとすると未保存確認が出る -> キャンセルして元に戻す
    app.key("Ctrl+F4")
    d = app.wait("最後のタブは未保存確認が出る", lambda st: st["dialog"], 5)
    c.ok("最後のタブで未保存確認が出る", len(d["buttons"]) == 3, d["buttons"])
    app.key("Esc")
    app.wait("確認をキャンセル", lambda st: st["dialog"] is None, 5)
    app.key("Ctrl+Z")
    app.key("Ctrl+S")
    c.ok("保存してクリーンに戻す", not any(t["dirty"] for t in app.state()["tabs"]))


def check_move_and_close_group(app):
    app.open(shape_h, 0, 0)
    app.open(shape_cpp, 0, 0)
    # 右にグループを作って移動
    app.command("editor.moveRight")
    s = app.wait("右のグループへ移動", lambda st: len(st["groups"]) == 2 and st, 5)
    g0, g1 = s["groups"][0], s["groups"][1]
    c.ok("shape.cpp が右グループへ移った",
         any(same(t.get("path"), shape_cpp) for t in g1["tabs"]) and
         not any(same(t.get("path"), shape_cpp) for t in g0["tabs"]),
         s["groups"])

    # 右グループの最後のタブを閉じるとグループが消える
    app.key("Ctrl+F4")
    s = app.wait("最後のタブを閉じてグループ消滅", lambda st: len(st["groups"]) == 1 and st, 5)
    c.ok("最後のタブを閉じるとグループが消える", len(s["groups"]) == 1)

    # 下に分割してから均等化
    app.ask("splitEditor", direction="down")
    s = app.wait("下に分割", lambda st: len(st["groups"]) == 2 and st, 5)
    c.ok("上下に並ぶ", s["groups"][0]["rect"][1] < s["groups"][1]["rect"][1], (s["groups"][0]["rect"], s["groups"][1]["rect"]))
    app.command("editor.evenGroups")
    app.command("editor.closeGroup")
    s = app.wait("グループを閉じる", lambda st: len(st["groups"]) == 1 and st, 5)
    c.ok("closeGroup でグループが閉じる", len(s["groups"]) == 1)


def check_markdown_and_asm_side_by_side(app):
    # Markdown を開いてプレビューを出す
    app.open(readme, 0, 0)
    app.command("markdown.preview")
    s = app.wait("Markdown プレビュー準備", lambda st: (st["markdown"]["ready"] or st["markdown"]["failed"]) and st, 25)
    c.ok("プレビューが開いた", s["markdown"]["open"] and s["markdown"]["ready"], s["markdown"])
    md_tab = next((t for g in s["groups"] for t in g["tabs"] if t.get("id") == "markdown"), None)
    c.ok("プレビューのタブ名が「プレビュー README.md」", md_tab is not None and md_tab["title"] == "プレビュー README.md", md_tab)

    # アセンブリも開き、プレビューとは別のグループに並べる
    app.open(main_cpp, 0, 0)
    app.key("Alt+2")
    s = app.wait("アセンブリ表示", lambda st: any(t.get("id") == "asm" for g in st["groups"] for t in g["tabs"]) and st, 15)
    asm_grp = group_of(s, lambda g: any(t.get("id") == "asm" for t in g["tabs"]))
    c.ok("アセンブリタブが作られた", asm_grp is not None)

    # asm タブをさらに下に分割移動して、プレビューとアセンブリが同時に見える状態にする
    app.ask("moveTabTo", tab="asm", group=asm_grp["id"], side="down")
    s = app.wait("プレビューとアセンブリを別グループに並置", lambda st: len(st["groups"]) == 3 and st, 5)
    md_active = any(t.get("id") == "markdown" and t["active"] for g in s["groups"] for t in g["tabs"])
    asm_active = any(t.get("id") == "asm" and t["active"] for g in s["groups"] for t in g["tabs"])
    c.ok("プレビューとアセンブリが同時に見えている", md_active and asm_active, s["groups"])
    app.shot("u13_md_and_asm")

    # アセンブリを閉じる (Alt+2 ではなくツールタブの移動・削除を確認)
    app.command("asm.toggle")
    s = app.wait("アセンブリへフォーカスか閉じる", lambda st: st, 5)
    if s["asm"]["visible"]:
        app.command("asm.toggle")
    app.wait("アセンブリが閉じる", lambda st: not st["asm"]["visible"], 5)

    # README.md を閉じるとプレビュータブも自動で閉じる
    app.open(readme, 0, 0)
    app.key("Ctrl+F4")
    s = app.wait("README.md を閉じるとプレビューも閉じる", lambda st: not st["markdown"]["open"] and st, 5)
    c.ok("md を閉じるとプレビューも消える", not s["markdown"]["open"] and
         not any(t.get("id") == "markdown" for g in s["groups"] for t in g["tabs"]))


def lp(x, y):
    return ((int(y) & 0xFFFF) << 16) | (int(x) & 0xFFFF)


def drag_start(app, hwnd, x0, y0, x1, y1, ctrl=False):
    flags = 0x0001 | (0x0008 if ctrl else 0)  # MK_LBUTTON | MK_CONTROL
    app.post(0x0201, flags, lp(x0, y0), hwnd)  # WM_LBUTTONDOWN
    # ドラッグしきい値を超えるよう中間点と目的地の 2 段階で動かす
    app.post(0x0200, flags, lp((x0 + x1) // 2, (y0 + y1) // 2), hwnd)  # WM_MOUSEMOVE
    app.post(0x0200, flags, lp(x1, y1), hwnd)


def drag_drop(app, hwnd, x1, y1, ctrl=False):
    flags = 0x0008 if ctrl else 0
    app.post(0x0202, flags, lp(x1, y1), hwnd)  # WM_LBUTTONUP


def check_tab_drag(app):
    # 1 グループに 3 タブ用意
    app.open(main_cpp, 0, 0)
    app.open(shape_h, 0, 0)
    app.open(shape_cpp, 0, 0)
    s = app.wait("3 タブ用意", lambda st: len(st["groups"]) == 1 and len(st["groups"][0]["tabs"]) >= 3 and st, 5)
    g0 = s["groups"][0]
    hwnd = int(g0["hwnd"])
    gx, gy, gw, gh = g0["rect"]

    # 1. タブ列で並べ替え (最後のタブを先頭へ)
    first_t = g0["tabs"][0]
    last_t = g0["tabs"][-1]
    sx = last_t["rect"][0] - gx + last_t["rect"][2] // 3
    sy = last_t["rect"][1] - gy + last_t["rect"][3] // 2
    tx = first_t["rect"][0] - gx + 4
    ty = sy
    drag_start(app, hwnd, sx, sy, tx, ty)
    s = app.wait("タブ列ドラッグ開始", lambda st: st["tabDrag"] and st["tabDrag"]["target"] and st["tabDrag"]["target"]["side"] == "tabbar" and st, 5)
    c.ok("タブ列の落とし先と案内ウィンドウが出る",
         s["tabDrag"]["target"]["side"] == "tabbar" and s["tabDrag"]["overlayVisible"], s["tabDrag"])
    drag_drop(app, hwnd, tx, ty)
    s = app.wait("タブ並べ替え完了", lambda st: st["tabDrag"] is None and st, 5)
    c.ok("先頭へ並べ替わった", same(s["groups"][0]["tabs"][0].get("path"), last_t["path"]), s["groups"][0]["tabs"])

    # 2. 右端へ落として横分割
    g0 = s["groups"][0]
    hwnd = int(g0["hwnd"])
    gx, gy, gw, gh = g0["rect"]
    t0 = g0["tabs"][0]
    sx = t0["rect"][0] - gx + t0["rect"][2] // 3
    sy = t0["rect"][1] - gy + t0["rect"][3] // 2
    rx, ry = gw - 30, gh // 2
    drag_start(app, hwnd, sx, sy, rx, ry)
    s = app.wait("右端ドラッグ案内", lambda st: st["tabDrag"] and st["tabDrag"]["target"] and st["tabDrag"]["target"]["side"] == "right" and st, 5)
    c.ok("右端の案内と重ねウィンドウが出る",
         s["tabDrag"]["target"]["side"] == "right" and s["tabDrag"]["overlayVisible"], s["tabDrag"])
    app.shot("u13_drag_right")
    drag_drop(app, hwnd, rx, ry)
    s = app.wait("右端ドロップで 2 グループ", lambda st: st["tabDrag"] is None and len(st["groups"]) == 2 and st, 5)
    c.ok("右端ドロップで横分割された", len(s["groups"]) == 2 and s["groups"][0]["rect"][0] < s["groups"][1]["rect"][0])

    # 3. 右グループの単独タブを左グループの中央へ落として統合 (元のグループが消える)
    g_left, g_right = s["groups"][0], s["groups"][1]
    rhwnd = int(g_right["hwnd"])
    rgx, rgy, _, _ = g_right["rect"]
    lgx, lgy, lgw, lgh = g_left["rect"]
    rt0 = g_right["tabs"][0]
    sx = rt0["rect"][0] - rgx + rt0["rect"][2] // 3
    sy = rt0["rect"][1] - rgy + rt0["rect"][3] // 2
    # 左グループ中央を右グループのクライアント座標で表す (X は負になる)
    cx = (lgx + lgw // 2) - rgx
    cy = (lgy + lgh // 2) - rgy
    drag_start(app, rhwnd, sx, sy, cx, cy)
    s = app.wait("中央ドラッグ案内", lambda st: st["tabDrag"] and st["tabDrag"]["target"] and st["tabDrag"]["target"]["side"] == "center" and st, 5)
    c.ok("中央の案内と重ねウィンドウが出る",
         s["tabDrag"]["target"]["side"] == "center" and s["tabDrag"]["overlayVisible"], s["tabDrag"])
    drag_drop(app, rhwnd, cx, cy)
    s = app.wait("中央ドロップで元グループ消滅", lambda st: st["tabDrag"] is None and len(st["groups"]) == 1 and st, 5)
    c.ok("中央へ落として元のグループが消えた", len(s["groups"]) == 1)

    # 4. 下端へ落として縦分割
    g0 = s["groups"][0]
    hwnd = int(g0["hwnd"])
    gx, gy, gw, gh = g0["rect"]
    t0 = g0["tabs"][0]
    sx = t0["rect"][0] - gx + t0["rect"][2] // 3
    sy = t0["rect"][1] - gy + t0["rect"][3] // 2
    dx, dy = gw // 2, gh - 25
    drag_start(app, hwnd, sx, sy, dx, dy)
    s = app.wait("下端ドラッグ案内", lambda st: st["tabDrag"] and st["tabDrag"]["target"] and st["tabDrag"]["target"]["side"] == "down" and st, 5)
    c.ok("下端の案内が出る", s["tabDrag"]["target"]["side"] == "down" and s["tabDrag"]["overlayVisible"], s["tabDrag"])
    drag_drop(app, hwnd, dx, dy)
    s = app.wait("下端ドロップで縦分割", lambda st: st["tabDrag"] is None and len(st["groups"]) == 2 and st, 5)
    c.ok("下端ドロップで縦分割された", s["groups"][0]["rect"][1] < s["groups"][1]["rect"][1])

    # 5. Esc でドラッグ取り消し
    g_top = s["groups"][0]
    thwnd = int(g_top["hwnd"])
    tgx, tgy, tgw, tgh = g_top["rect"]
    tt0 = g_top["tabs"][0]
    sx = tt0["rect"][0] - tgx + tt0["rect"][2] // 3
    sy = tt0["rect"][1] - tgy + tt0["rect"][3] // 2
    drag_start(app, thwnd, sx, sy, tgw - 25, tgh // 2)
    s = app.wait("Esc テスト用ドラッグ中", lambda st: st["tabDrag"] and st["tabDrag"]["overlayVisible"] and st, 5)
    app.key("Esc")
    s = app.wait("Esc でドラッグ取り消し", lambda st: st["tabDrag"] is None and st, 5)
    c.ok("Esc で取り消されグループ数は変わらない", len(s["groups"]) == 2 and s["tabDrag"] is None)

    # 掃除して 1 グループへ戻す
    app.command("editor.closeGroup")
    app.wait("1 グループへ戻す", lambda st: len(st["groups"]) == 1, 5)


def check_findbar_focus(app):
    # 確実 4: 別グループの検索バーをクリック/フォーカスすると、そのグループが今のグループになる
    app.open(main_cpp, 0, 0)
    app.key("Ctrl+F")
    app.type("sum")
    app.wait("グループ 1 の検索バー表示", lambda st: st["find"]["visible"] and st["find"]["count"] > 0, 5)

    app.command("editor.splitRight")
    app.open(shape_h, 0, 0)
    s = app.wait("グループ 2 が今のグループ", lambda st: len(st["groups"]) == 2 and st["groups"][1]["current"] and st, 5)
    c.ok("グループ 2 がアクティブ", same(s["active"], shape_h) and s["groups"][1]["current"])

    # グループ 1 の検索バーをクリック
    app.click(int(s["groups"][0]["findHwnd"]), 10, 10)
    s = app.wait("グループ 1 の検索バーで今のグループが切り替わる", lambda st: st["groups"][0]["current"] and st, 5)
    c.ok("検索バー操作でグループ 1 が current/focused になる",
         s["groups"][0]["current"] and s["groups"][0]["focused"] and same(s["active"], main_cpp), s["groups"])

    # 後片付け
    app.key("Esc")
    app.command("editor.focusNextGroup")
    app.command("editor.closeGroup")
    app.wait("1 グループへ戻す", lambda st: len(st["groups"]) == 1, 5)


def check_unloaded_dup_move():
    # 確実 3: 2 グループに同じファイル (2 つ目は裏タブ) で再起動し、片方を未保存編集して移動しても内容が残る
    with App(exe, work / "data_dup", proj, shots=work) as app:
        app.open(main_cpp, 0, 0)
        app.command("editor.splitRight")
        app.open(shape_h, 0, 0)  # グループ 2 では main_cpp が裏タブになる
        app.command("editor.focusNextGroup")
        s = app.wait("グループ 1 が前面", lambda st: len(st["groups"]) == 2 and st["groups"][0]["current"] and st, 5)
        c.ok("再起動前の準備完了", same(s["active"], main_cpp) and len(s["groups"][1]["tabs"]) == 2)
        c.ok("準備終了", app.close(timeout=10) == 0)

    with App(exe, work / "data_dup", shots=work) as app:
        s = app.wait("重複タブ復元", lambda st: len(st["groups"]) == 2 and same(st["active"], main_cpp) and st, 10)
        g1_id = s["groups"][1]["id"]
        app.type("// KEEP_ME\n")
        c.ok("未保存編集が入った", "// KEEP_ME" in app.text())
        app.ask("moveTabTo", tab=str(main_cpp), group=g1_id, side="center")
        s = app.wait("裏タブのあるグループへ移動", lambda st: len(st["groups"]) == 1 and same(st["active"], main_cpp) and st, 5)
        c.ok("未保存の変更が消えずに残る", "// KEEP_ME" in app.text() and any(t["dirty"] for t in s["tabs"]), app.text()[:60])
        app.key("Ctrl+Z")
        app.key("Ctrl+S")
        c.ok("重複移動テスト終了", app.close(timeout=10) == 0)


def check_session_restore():
    # 分割 + アセンブリを開いた状態で閉じて再起動
    with App(exe, work / "data_session", proj, shots=work) as app:
        app.open(main_cpp, 2, 0)
        app.command("editor.splitRight")
        app.open(shape_h, 1, 0)
        s = app.wait("2 グループ用意", lambda st: len(st["groups"]) == 2 and st, 5)
        c.ok("終了前に 2 グループ", len(s["groups"]) == 2)
        app.shot("u13_before_close")
        c.ok("正常終了", app.close(timeout=10) == 0)

    with App(exe, work / "data_session", shots=work) as app:
        s = app.wait("分割セッション復元", lambda st: len(st["groups"]) == 2 and st["active"] and st, 10)
        c.ok("次回起動で 2 グループが復元された", len(s["groups"]) == 2, s["groups"])
        c.ok("各グループのファイルが復元された",
             any(same(t.get("path"), main_cpp) for t in s["groups"][0]["tabs"]) and
             any(same(t.get("path"), shape_h) for t in s["groups"][1]["tabs"]),
             s["groups"])
        app.shot("u13_restored")
        c.ok("復元後の正常終了", app.close(timeout=10) == 0)


with App(exe, work / "data", proj, shots=work) as app:
    c.step("split_and_shared_doc", lambda: check_split_and_shared_doc(app))
    c.step("move_and_close_group", lambda: check_move_and_close_group(app))
    c.step("tab_drag", lambda: check_tab_drag(app))
    c.step("findbar_focus", lambda: check_findbar_focus(app))
    c.step("markdown_and_asm_side_by_side", lambda: check_markdown_and_asm_side_by_side(app))
    c.step("close_app", lambda: c.ok("終了", app.close(timeout=10) == 0))

c.step("unloaded_dup_move", check_unloaded_dup_move)
c.step("session_restore", check_session_restore)
c.finish()
