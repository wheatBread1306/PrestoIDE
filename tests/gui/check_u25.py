"""U25: プラグイン (起動時の遅延読み込み、メニュー登録、起動とウィンドウ埋め込み、getCurrentSelection、終了と再起動、壊れた定義、ハング検知)。
python tests/gui/check_u25.py --dir build-dev
"""
import ctypes
from ctypes import wintypes
import json
import shutil
import time
from pathlib import Path

from guilib import App, Checker, capture, make_project, setup

user32 = ctypes.WinDLL("user32", use_last_error=True)
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)

user32.IsWindow.argtypes = [wintypes.HWND]
user32.IsChild.argtypes = [wintypes.HWND, wintypes.HWND]
user32.GetWindowLongPtrW.argtypes = [wintypes.HWND, ctypes.c_int]
user32.GetWindowLongPtrW.restype = ctypes.c_ssize_t
user32.GetWindowRect.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.RECT)]

kernel32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
kernel32.OpenProcess.restype = wintypes.HANDLE
kernel32.TerminateProcess.argtypes = [wintypes.HANDLE, wintypes.UINT]
kernel32.CloseHandle.argtypes = [wintypes.HANDLE]

GWL_STYLE = -16
WS_CHILD = 0x40000000
PROCESS_TERMINATE = 0x0001


def kill_pid(pid: int):
    if not pid:
        return
    h = kernel32.OpenProcess(PROCESS_TERMINATE, False, pid)
    if h:
        try:
            kernel32.TerminateProcess(h, 99)
        finally:
            kernel32.CloseHandle(h)


def find_runtime(st, name="hello"):
    for rt in st.get("plugin", {}).get("runtimes", []):
        if rt.get("name") == name:
            return rt
    return None


def find_menu_group(menu_items, group_text):
    for item in menu_items:
        if item.get("text") == group_text:
            return item
    return None


def rect_has_varied_pixels(hwnd, target_hwnd):
    """target_hwnd の領域を capture(main_hwnd) から切り出して、真っ白・真っ黒・単色でないことを確かめる。"""
    main_rc = wintypes.RECT()
    sub_rc = wintypes.RECT()
    user32.GetWindowRect(hwnd, ctypes.byref(main_rc))
    user32.GetWindowRect(target_hwnd, ctypes.byref(sub_rc))
    w, h, bgra = capture(hwnd)
    x0 = max(0, sub_rc.left - main_rc.left)
    y0 = max(0, sub_rc.top - main_rc.top)
    x1 = min(w, sub_rc.right - main_rc.left)
    y1 = min(h, sub_rc.bottom - main_rc.top)
    if x1 - x0 < 20 or y1 - y0 < 20:
        return False, f"rect too small: {(x0, y0, x1, y1)}"
    colors = set()
    for y in range(y0 + 4, y1 - 4, 4):
        row = y * w * 4
        for x in range(x0 + 4, x1 - 4, 4):
            idx = row + x * 4
            b, g, r = bgra[idx], bgra[idx + 1], bgra[idx + 2]
            colors.add((r, g, b))
            if len(colors) >= 6:
                return True, f"colors>={len(colors)}"
    return False, f"only {len(colors)} colors: {sorted(colors)}"


exe, work = setup("u25")
c = Checker()
proj = make_project(work / "proj")
data_dir = work / "data"

# ビルドされた plugin_hello.exe を探して plugins/hello/bin/ へ配置する
plugin_hello_exe = exe.parent / "plugin_hello.exe"
if not plugin_hello_exe.exists():
    raise RuntimeError(f"plugin_hello.exe が見つかりません: {plugin_hello_exe}")

hello_dir = data_dir / "plugins" / "hello"
(hello_dir / "bin").mkdir(parents=True, exist_ok=True)
shutil.copy2(plugin_hello_exe, hello_dir / "bin" / "plugin-hello.exe")
(hello_dir / "plugin.json").write_text(
    json.dumps({
        "name": "hello",
        "title": "Hello プラグイン",
        "exe": "bin/plugin-hello.exe",
        "args": [],
        "commands": [
            {"id": "show", "title": "Hello を表示"},
            {"id": "refresh", "title": "Hello を更新"},
            {"id": "hang", "title": "固まるテスト"},
        ],
    }, ensure_ascii=False, indent=2),
    encoding="utf-8",
)


def run_checks(app):
    # 1. 起動しただけではプラグインのプロセスが動いていないこと
    st0 = app.state()
    loaded_names = [p["name"] for p in st0.get("plugin", {}).get("loaded", [])]
    c.ok("起動時に plugin.json が読み込まれる", "hello" in loaded_names, loaded_names)
    rt0 = find_runtime(st0, "hello")
    c.ok("起動しただけではプラグインのプロセスは動いていない", rt0 is None or not rt0.get("running"), rt0)

    # 2. ≡ メニューの「プラグイン」分類に plugin.hello.show があること
    menu = app.ask("menu")
    c.ok("未分類のコマンドがない", len(menu.get("unclassified", [])) == 0, menu.get("unclassified"))
    pg = find_menu_group(menu.get("items", []), "プラグイン")
    child_ids = [ch.get("id") for ch in (pg.get("children", []) if pg else [])]
    c.ok("≡ メニューの「プラグイン」分類に plugin.hello.show がある",
         pg is not None and "plugin.hello.show" in child_ids, child_ids)

    # 3. plugin.hello.show で起動し、タブが出てウィンドウが埋め込まれること
    app.ask("command", id="plugin.hello.show")
    st1 = app.wait(
        "プラグインが起動してウィンドウが埋め込まれる",
        lambda st: (rt := find_runtime(st, "hello"))
        and rt.get("running")
        and rt.get("pid", 0) > 0
        and rt.get("tab", {}).get("state") == "attached"
        and rt.get("tab", {}).get("embeddedHwnd", 0) != 0
        and st,
        15,
    )
    rt1 = find_runtime(st1, "hello")
    pid1 = rt1["pid"]
    emb_hwnd = rt1["tab"]["embeddedHwnd"]
    tab_hwnd = rt1["tab"]["tabHwnd"]

    # 埋め込みウィンドウの描画が反映されるのを少し待つ
    time.sleep(0.3)
    app.shot("plugin_hello")

    is_child = bool(user32.IsChild(app.hwnd, emb_hwnd))
    style = user32.GetWindowLongPtrW(emb_hwnd, GWL_STYLE)
    c.ok("プラグインのウィンドウが PrestoIDE の子ウィンドウになっている",
         is_child and bool(style & WS_CHILD),
         {"is_child": is_child, "style": hex(style)})

    varied, detail = rect_has_varied_pixels(app.hwnd, tab_hwnd)
    c.ok("プラグインのウィンドウに描画がある (真っ白・真っ黒でない)", varied, detail)

    # 4. ファイルを開いて選択範囲を変え、plugin.hello.refresh で getCurrentSelection が届くこと
    main_cpp = proj / "src" / "main.cpp"
    app.ask("open", path=str(main_cpp), line=0, col=0)
    app.ask("caret", line=0, col=0)
    app.ask("key", chord="Shift+Right")
    app.ask("key", chord="Shift+Right")
    app.ask("key", chord="Shift+Right")
    app.ask("key", chord="Shift+Right")
    app.ask("key", chord="Shift+Right")
    app.ask("command", id="plugin.hello.refresh")
    st_ref = app.wait(
        "refresh で getCurrentSelection の結果がプラグインに届く",
        lambda st: (rt := find_runtime(st, "hello"))
        and any("main.cpp" in ln and "#incl" in ln for ln in rt.get("stderr", []))
        and st,
        10,
    )
    c.ok("getCurrentSelection の値がプラグインに届いた",
         any("main.cpp" in ln and "#incl" in ln for ln in find_runtime(st_ref, "hello").get("stderr", [])),
         find_runtime(st_ref, "hello").get("stderr", []))

    # 5. PID でプラグインを強制終了 → 本体は残り、タブに終了表示 → 再起動ボタンで復活
    kill_pid(pid1)
    st_exit = app.wait(
        "プラグイン終了後にタブが exited になる",
        lambda st: (rt := find_runtime(st, "hello"))
        and not rt.get("running")
        and rt.get("tab", {}).get("state") == "exited"
        and "restart" in rt.get("tab", {}).get("buttons", [])
        and st,
        10,
    )
    app.shot("plugin_exited")
    c.ok("プラグインを PID で止めても本体が残り exited 表示になる",
         find_runtime(st_exit, "hello")["tab"]["state"] == "exited")

    app.ask("plugin.pressTab", name="hello", id="restart")
    st_restart = app.wait(
        "再起動ボタンでプラグインが再び起動・埋め込みされる",
        lambda st: (rt := find_runtime(st, "hello"))
        and rt.get("running")
        and rt.get("pid", 0) > 0
        and rt.get("pid") != pid1
        and rt.get("tab", {}).get("state") == "attached"
        and st,
        15,
    )
    pid2 = find_runtime(st_restart, "hello")["pid"]
    c.ok("再起動で新しい PID で復帰した", pid2 != pid1 and pid2 > 0, {"pid1": pid1, "pid2": pid2})

    # 6. 壊れた plugin.json を置いて plugin.reload → 問題一覧に出て hello は使える
    broken_dir = data_dir / "plugins" / "broken"
    broken_dir.mkdir(parents=True, exist_ok=True)
    (broken_dir / "plugin.json").write_text("{ invalid json", encoding="utf-8")
    app.ask("command", id="plugin.reload")
    st_reload = app.wait(
        "壊れた plugin.json が問題一覧に出る",
        lambda st: any("broken" in p.get("title", "") or "broken" in p.get("detail", "") for p in st.get("problems", []))
        and st,
        10,
    )
    c.ok("壊れた plugin.json が問題一覧に出て、hello は残る",
         any("hello" == p["name"] for p in st_reload["plugin"]["loaded"]),
         st_reload["problems"])

    # 7. ハング検知 (PRESTOIDE_PLUGIN_TEST=1 で hang コマンドを実行)
    app.ask("command", id="plugin.hello.hang")
    st_hang = app.wait(
        "プラグインが固まると unresponsive になり本体は応答し続ける",
        lambda st: (rt := find_runtime(st, "hello"))
        and rt.get("tab", {}).get("state") == "unresponsive"
        and "stop" in rt.get("tab", {}).get("buttons", [])
        and "wait" in rt.get("tab", {}).get("buttons", [])
        and st,
        15,
    )
    app.shot("plugin_hang")
    c.ok("固まったプラグインが切り離され本体は応答し続ける",
         find_runtime(st_hang, "hello")["tab"]["state"] == "unresponsive")

    # 最後に固まったプラグインプロセスを PID で止める
    kill_pid(pid2)


with App(exe, data_dir, proj, shots=work, extra_env={"PRESTOIDE_PLUGIN_TEST": "1"}) as app:
    c.step("plugin", lambda: run_checks(app))
c.finish()
