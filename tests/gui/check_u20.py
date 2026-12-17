"""U20: 「ファイル」メニュー (VS Code 並び)、起動時の開き方 (lastClosed / 他ウィンドウ / --new-window)、別名保存、元に戻す、フォルダーを閉じる。
python tests/gui/check_u20.py --dir build-dev
"""
import json
import time
from ctypes import wintypes
from pathlib import Path

from guilib import App, Checker, kernel32, make_project, setup

kernel32.TerminateProcess.argtypes = [wintypes.HANDLE, wintypes.UINT]
kernel32.TerminateProcess.restype = wintypes.BOOL
kernel32.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
kernel32.WaitForSingleObject.restype = wintypes.DWORD


def pid_alive(pid):
    h = kernel32.OpenProcess(0x100000, False, pid)  # SYNCHRONIZE
    if not h:
        return False
    res = kernel32.WaitForSingleObject(h, 0)
    kernel32.CloseHandle(h)
    return res != 0


def terminate_pid(pid):
    h = kernel32.OpenProcess(0x0001 | 0x100000, False, pid)
    if not h:
        return
    kernel32.TerminateProcess(h, 1)
    kernel32.WaitForSingleObject(h, 5000)
    kernel32.CloseHandle(h)


class LaunchedProc:
    """起動済み PID を App と同じインターフェースで扱うための薄い包み (自分が起動した PID だけ)。"""

    def __init__(self, pid):
        self.pid = pid
        self.returncode = 0

    def poll(self):
        return None if pid_alive(self.pid) else 0

    def wait(self, timeout=5):
        h = kernel32.OpenProcess(0x100000, False, self.pid)
        if not h:
            return 0
        res = kernel32.WaitForSingleObject(h, int(timeout * 1000))
        kernel32.CloseHandle(h)
        if res != 0:
            raise RuntimeError(f"PID {self.pid} が {timeout} 秒以内に終了しない")
        return 0

    def kill(self):
        terminate_pid(self.pid)


def attach_launched(data_dir, shots, timeout=15):
    """test-launched.json を待ち、その PID のメインウィンドウに接続した App を返す。"""
    marker = Path(data_dir) / "test-launched.json"
    end = time.time() + timeout
    info = None
    while time.time() < end:
        if marker.exists():
            try:
                info = json.loads(marker.read_text("utf-8"))
                if info.get("pid"):
                    break
            except Exception:
                pass
        time.sleep(0.05)
    if not info:
        raise RuntimeError("新しいウィンドウの起動記録 (test-launched.json) が出ない")
    pid = int(info["pid"])
    app = object.__new__(App)
    app.data = Path(data_dir)
    app.shots = Path(shots)
    app.proc = LaunchedProc(pid)
    try:
        app.hwnd = app._find(timeout)
    except Exception:
        app.kill()
        raise
    return app, info.get("target", "")


def same(a, b):
    return a is not None and Path(a).resolve() == Path(b).resolve()


exe, work = setup("u20")
c = Checker()
data_dir = work / "data"
proj1 = make_project(work / "proj1")
proj2 = make_project(work / "proj2")
managed_apps = []

EXPECTED_FILE_MENU = [
    ("file.new", "新しいファイル…\tAlt+Insert"),
    ("file.newFolder", "新しいフォルダー…"),
    ("app.newWindow", "新しいウィンドウ"),
    ("project.new", "新しいプロジェクト…"),
    ("project.saveTemplate", "今のフォルダーをテンプレートとして保存…"),
    ("", ""),
    ("app.openFileDialog", "ファイルを開く…"),
    ("app.open", "フォルダーを開く…\tCtrl+O"),
    ("app.openRecent", "最近使用した項目を開く…"),
    ("app.openFile", "このファイルを単独で開く"),
    ("", ""),
    ("file.save", "保存"),
    ("file.saveAs", "名前を付けて保存…"),
    ("file.saveAll", "すべて保存\tCtrl+S"),
    ("", ""),
    ("file.revert", "ファイルを元に戻す"),
    ("file.close", "エディターを閉じる\tCtrl+F4"),
    ("app.closeFolder", "フォルダーを閉じる"),
    ("app.quit", "ウィンドウを閉じる\tAlt+F4"),
]


def file_menu_of(app):
    m = app.ask("menu")
    c.ok("分類なしのコマンドがない", m["unclassified"] == [], m["unclassified"])
    return next((i.get("children", []) for i in m["items"] if i["text"] == "ファイル"), [])


def step_menu_and_file_ops():
    app = App(exe, data_dir, proj1, shots=work)
    managed_apps.append(app)
    app.wait("proj1 起動", lambda s: s["startupMs"] >= 0 and same(s["root"], proj1), 10)

    main_cpp = proj1 / "src/main.cpp"
    shape_h = proj1 / "src/shape.h"
    app.open(main_cpp, 0, 0)

    # 1) 「ファイル」メニューの並びと文言・キー
    fm = file_menu_of(app)
    got = [(ch["id"], ch["text"]) for ch in fm]
    c.ok("≡ メニューの「ファイル」の並びと文言が VS Code 通り", got == EXPECTED_FILE_MENU, got)

    by_id = {ch["id"]: ch for ch in fm if ch["id"]}
    c.ok("ファイルタブ表示中は保存・別名保存・元に戻す・フォルダーを閉じるが有効",
         by_id["file.save"]["enabled"]
         and by_id["file.saveAs"]["enabled"]
         and by_id["file.revert"]["enabled"]
         and by_id["app.closeFolder"]["enabled"],
         {k: by_id[k]["enabled"] for k in ("file.save", "file.saveAs", "file.revert", "app.closeFolder")})

    # 2) file.save は今のファイルだけ保存
    app.open(shape_h, 0, 0)
    orig_h = shape_h.read_bytes().decode("utf-8")
    app.type("// dirty h\n")
    app.open(main_cpp, 0, 0)
    orig_main = main_cpp.read_bytes().decode("utf-8")
    app.type("// dirty main\n")
    app.command("file.save")
    c.ok("file.save で今のファイルだけ保存される",
         main_cpp.read_bytes().decode("utf-8").startswith("// dirty main\n")
         and shape_h.read_bytes().decode("utf-8") == orig_h)

    # main.cpp を元に戻して保存
    main_cpp.write_bytes(orig_main.encode("utf-8"))
    app.wait("main.cpp 同期", lambda s: app.text() == orig_main, 5)

    # 3) file.revert で未保存の変更を確認付きで破棄して読み直す
    app.open(shape_h, 0, 0)
    c.ok("shape.h は未保存のまま", any(same(t["path"], shape_h) and t["dirty"] for t in app.state()["tabs"]))
    app.command("file.revert")
    dlg = app.wait("元に戻す確認", lambda s: s["dialog"] and s["dialog"], 5)
    c.ok("未保存の revert で確認ダイアログが出る", len(dlg["buttons"]) == 2 and dlg["buttons"][0] == "元に戻す", dlg)
    app.ask("dialog", button=0)
    app.wait("revert 完了", lambda s: s["dialog"] is None and app.text() == orig_h, 5)
    c.ok("file.revert でディスクの内容に戻り dirty が消える",
         app.text() == orig_h and not any(same(t["path"], shape_h) and t["dirty"] for t in app.state()["tabs"]))

    # 4) file.saveAs で別名保存し、タブが新しいパスに替わる
    app.open(main_cpp, 0, 0)
    app.type("// saved-as copy\n")
    saved_as = proj1 / "src/main_copy.cpp"
    app.ask("nextSaveDialog", path=str(saved_as))
    app.command("file.saveAs")
    app.wait("別名保存のタブ切替", lambda s: same(s["active"], saved_as), 5)
    c.ok("file.saveAs で新しいファイルが書かれ、元のファイルは変わらず、タブが切り替わる",
         saved_as.exists()
         and saved_as.read_bytes().decode("utf-8").startswith("// saved-as copy\n")
         and main_cpp.read_bytes().decode("utf-8") == orig_main
         and same(app.state()["active"], saved_as)
         and not any(same(t["path"], saved_as) and t["dirty"] for t in app.state()["tabs"]))

    # 5) 別のウィンドウが開いている間に引数なしで起動すると、ようこそ画面になる
    second = App(exe, data_dir, shots=work)
    managed_apps.append(second)
    s2 = second.wait("2 つ目のウィンドウはようこそ画面", lambda s: s["startupMs"] >= 0 and s["welcome"] and s, 10)
    c.ok("ほかのウィンドウが開いていれば引数なしでようこそ画面になる", s2["welcome"] is True)
    second.close(10)

    # 6) app.newWindow で新しいウィンドウがようこそ画面で開く
    marker = data_dir / "test-launched.json"
    marker.unlink(missing_ok=True)
    app.command("app.newWindow")
    nw, nw_target = attach_launched(data_dir, work, timeout=15)
    managed_apps.append(nw)
    s_nw = nw.wait("新しいウィンドウ起動", lambda s: s["startupMs"] >= 0 and s["welcome"] and s, 10)
    c.ok("app.newWindow でようこそ画面の新しいウィンドウが開く", s_nw["welcome"] is True and nw_target == "")
    nw.close(10)

    # 7) proj1 のウィンドウを閉じる -> lastClosed = proj1 -> 引数なしで起動すると proj1 が開く
    c.ok("proj1 のウィンドウを閉じる", app.close(10) == 0)

    reopened = App(exe, data_dir, shots=work)
    managed_apps.append(reopened)
    s_re = reopened.wait("前回のフォルダーを復元", lambda s: s["startupMs"] >= 0 and not s["welcome"] and s, 10)
    c.ok("フォルダーを開いて閉じた後、引数なし起動でそのフォルダーが開く", same(s_re["root"], proj1), s_re["root"])

    # 8) app.closeFolder -> ようこそ画面で開き直す -> 閉じる -> 引数なしで起動するとようこそ画面
    marker.unlink(missing_ok=True)
    reopened.command("app.closeFolder")
    welcome_app, closed_target = attach_launched(data_dir, work, timeout=15)
    managed_apps.append(welcome_app)
    reopened.proc.wait(10)
    s_w = welcome_app.wait("closeFolder 後のようこそ画面", lambda s: s["startupMs"] >= 0 and s["welcome"] and s, 10)
    c.ok("app.closeFolder でようこそ画面のウィンドウに開き直る", s_w["welcome"] is True and closed_target == "")

    # ようこそ画面の「≡」メニューでフォルダー不要コマンドが有効・要フォルダーが無効
    fm_w = file_menu_of(welcome_app)
    by_id_w = {ch["id"]: ch for ch in fm_w if ch["id"]}
    c.ok("ようこそ画面で新しいウィンドウ・新しいプロジェクト・開く系・ウィンドウを閉じるが有効",
         by_id_w["app.newWindow"]["enabled"]
         and by_id_w["project.new"]["enabled"]
         and by_id_w["app.openFileDialog"]["enabled"]
         and by_id_w["app.open"]["enabled"]
         and by_id_w["app.openRecent"]["enabled"]
         and by_id_w["app.quit"]["enabled"])
    c.ok("ようこそ画面でフォルダー・ファイルが必要なコマンドが無効",
         not by_id_w["file.new"]["enabled"]
         and not by_id_w["file.save"]["enabled"]
         and not by_id_w["file.saveAs"]["enabled"]
         and not by_id_w["file.revert"]["enabled"]
         and not by_id_w["app.closeFolder"]["enabled"])

    # ようこそ画面の「最近」と「その他…」
    ws = s_w.get("welcomeState") or {}
    c.ok("ようこそ画面の「最近」に proj1 と「その他…」が出る",
         any(same(r["path"], proj1) for r in ws.get("recent", [])) and ws.get("more") is not None, ws)
    welcome_app.shot("welcome_recent")

    # app.openRecent で ui::pick が開く
    welcome_app.command("app.openRecent")
    pick = welcome_app.wait("最近使用した項目一覧", lambda s: s["pick"] and s["pick"]["visible"] and s["pick"], 5)
    c.ok("app.openRecent で最近のフォルダー一覧が出る", any("proj1" in v for v in pick["visible"]), pick["visible"])
    welcome_app.key("Esc")
    welcome_app.wait("一覧を閉じる", lambda s: s["pick"] is None, 5)

    # ようこそ画面を閉じる -> lastClosed = "" -> 引数なし起動でようこそ画面
    c.ok("ようこそ画面を閉じる", welcome_app.close(10) == 0)

    after_welcome = App(exe, data_dir, shots=work)
    managed_apps.append(after_welcome)
    s_aw = after_welcome.wait("ようこそ画面終了後の再起動", lambda s: s["startupMs"] >= 0 and s["welcome"] and s, 10)
    c.ok("ようこそ画面で閉じた後、引数なし起動でようこそ画面になる", s_aw["welcome"] is True)
    after_welcome.close(10)


try:
    c.step("file_menu_and_startup", step_menu_and_file_ops)
finally:
    for a in reversed(managed_apps):
        a.kill()

c.finish()
