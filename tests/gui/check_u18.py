"""U18: ようこそ画面の作り直しと「新しいプロジェクト…」(コンソール、Win32 GUI、WebAssembly)。
python tests/gui/check_u18.py --dir build-dev
"""
import ctypes
import json
import os
import time
from ctypes import wintypes
from pathlib import Path

from guilib import App, Checker, WINDOW_CLASS, WNDENUMPROC, kernel32, setup, user32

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
    return app, Path(info["target"])


def same(a, b):
    return a is not None and Path(a).resolve() == Path(b).resolve()


exe, work = setup("u18")
c = Checker()
projects_dir = work / "projects"
projects_dir.mkdir(parents=True, exist_ok=True)
data_dir = work / "data"

managed_apps = []


def run_flow():
    # 1) ようこそ画面の確認とスクリーンショット
    welcome_app = App(exe, data_dir, shots=work)
    managed_apps.append(welcome_app)
    s = welcome_app.wait("ようこそ画面", lambda s: s["startupMs"] >= 0 and s["welcome"] and s, 10)
    ws = s.get("welcomeState") or {}
    action_labels = [a["label"] for a in ws.get("actions", [])]
    c.ok("ようこそ画面に「新しいプロジェクト…」がある", "新しいプロジェクト…" in action_labels, action_labels)
    c.ok("ようこそ画面に「フォルダーを開く…」と「ファイルを開く…」がある",
         "フォルダーを開く…" in action_labels and "ファイルを開く…" in action_labels, action_labels)

    m = welcome_app.ask("menu")
    file_menu = next((i.get("children", []) for i in m["items"] if i["text"] == "ファイル"), [])
    c.ok("≡ メニューの「ファイル」に project.new がある",
         any(ch["id"] == "project.new" for ch in file_menu), [ch["id"] for ch in file_menu])
    c.ok("分類なしのコマンドがない", m["unclassified"] == [], m["unclassified"])

    welcome_app.shot("welcome")

    # 2) ようこそ画面から project.new でコンソール アプリを作成
    marker = data_dir / "test-launched.json"
    marker.unlink(missing_ok=True)
    welcome_app.ask("nextFolderDialog", path=str(projects_dir))
    welcome_app.command("project.new")
    pick = welcome_app.wait("プリセット選択", lambda s: s["pick"] and s["pick"]["visible"] and s["pick"], 5)
    c.ok("プリセット 3 つとテンプレートのフォルダーを開く…が並ぶ",
         len(pick["visible"]) == 4 and "コンソール アプリ" in pick["visible"][0]
         and "テンプレートのフォルダーを開く…" in pick["visible"][-1], pick["visible"])
    welcome_app.key("Enter")

    dlg = welcome_app.wait("名前入力", lambda s: s["dialog"] and s["dialog"], 5)
    # 無効な名前は理由を出して聞き直す
    welcome_app.type("1bad")
    welcome_app.key("Enter")
    dlg2 = welcome_app.wait("無効な名前の再入力", lambda s: s["dialog"] and "先頭は英字" in s["dialog"]["title"] and s["dialog"], 5)
    c.ok("無効なプロジェクト名を弾いて聞き直す", "先頭は英字" in dlg2["title"], dlg2["title"])

    welcome_app.type("hello_console")
    welcome_app.key("Enter")
    confirm = welcome_app.wait("作成の確認", lambda s: s["dialog"] and len(s["dialog"]["buttons"]) == 3 and s["dialog"], 5)
    c.ok("確認ダイアログの文言とボタン",
         "コンソール アプリ" in confirm["detail"] and confirm["buttons"] == ["作成", "Git なしで作成", "キャンセル"],
         confirm)
    welcome_app.ask("dialog", button=0)  # 作成 (git init あり)

    console_app, launched_target = attach_launched(data_dir, work, timeout=20)
    managed_apps.append(console_app)
    welcome_app.proc.wait(10)  # ようこそ画面のウィンドウは閉じている

    console_dir = projects_dir / "hello_console"
    c.ok("コンソール アプリのファイルと .git ができる",
         (console_dir / "CMakeLists.txt").exists() and (console_dir / "src/main.cpp").exists()
         and (console_dir / ".gitignore").exists() and (console_dir / ".git").exists(),
         list(p.name for p in console_dir.iterdir()) if console_dir.exists() else "missing")
    c.ok("作ったフォルダーが開く", same(launched_target, console_dir))

    s = console_app.wait("コンソール構成", lambda s: s["build"]["state"] in ("ready", "failed") and s, 120)
    c.ok("コンソール アプリの構成に成功", s["build"]["state"] == "ready", s.get("problems"))
    c.ok("ターゲット hello_console が選ばれる", s["target"]["selected"] == "hello_console", s["target"])

    console_app.key("Shift+F10")
    run_text = console_app.wait("コンソール実行", lambda s: "Hello, hello_console!" in s["build"]["run"]["text"] and s["build"]["run"]["text"], 120)
    console_app.wait("コンソール終了", lambda s: not s["build"]["run"]["running"] and "終了コード 0" in s["build"]["run"]["text"], 15)
    c.ok("コンソール アプリのビルドと実行が通る", "Hello, hello_console!" in run_text, run_text[-160:])

    # 3) フォルダーを開いたウィンドウから Win32 GUI アプリを作成 (新しいウィンドウで開く)
    marker.unlink(missing_ok=True)
    console_app.ask("nextFolderDialog", path=str(projects_dir))
    console_app.command("project.new")
    console_app.wait("Win32 プリセット選択", lambda s: s["pick"] and s["pick"]["visible"], 5)
    console_app.key("Down")
    console_app.key("Enter")
    console_app.wait("Win32 名前入力", lambda s: s["dialog"], 5)
    console_app.type("hello_win32")
    console_app.key("Enter")
    console_app.wait("Win32 確認", lambda s: s["dialog"] and len(s["dialog"]["buttons"]) == 3, 5)
    console_app.ask("dialog", button=0)

    win32_app, win32_target = attach_launched(data_dir, work, timeout=20)
    managed_apps.append(win32_app)
    win32_dir = projects_dir / "hello_win32"
    c.ok("Win32 GUI アプリのファイルと .git ができ、新しいウィンドウで開く",
         (win32_dir / "CMakeLists.txt").exists() and (win32_dir / "src/main.cpp").exists()
         and (win32_dir / ".git").exists() and same(win32_target, win32_dir) and console_app.proc.poll() is None)

    s = win32_app.wait("Win32 構成", lambda s: s["build"]["state"] in ("ready", "failed") and s, 120)
    c.ok("Win32 GUI アプリの構成に成功", s["build"]["state"] == "ready", s.get("problems"))
    win32_app.key("Ctrl+F9")
    s = win32_app.wait("Win32 ビルド", lambda s: s["build"]["last"] and not s["build"]["building"] and s, 120)
    c.ok("Win32 GUI アプリのビルドが通る", s["build"]["last"]["ok"] is True and s["build"]["last"]["errors"] == 0, s["build"]["last"])
    win32_app.close(10)

    # 4) WebAssembly (Emscripten) アプリを作成 (Git なしで作成)
    marker.unlink(missing_ok=True)
    console_app.ask("nextFolderDialog", path=str(projects_dir))
    console_app.command("project.new")
    console_app.wait("WASM プリセット選択", lambda s: s["pick"] and s["pick"]["visible"], 5)
    console_app.key("Down")
    console_app.key("Down")
    console_app.key("Enter")
    console_app.wait("WASM 名前入力", lambda s: s["dialog"], 5)
    console_app.type("hello_wasm")
    console_app.key("Enter")
    console_app.wait("WASM 確認", lambda s: s["dialog"] and len(s["dialog"]["buttons"]) == 3, 5)
    console_app.ask("dialog", button=1)  # Git なしで作成

    wasm_app, wasm_target = attach_launched(data_dir, work, timeout=20)
    managed_apps.append(wasm_app)
    wasm_dir = projects_dir / "hello_wasm"
    c.ok("WebAssembly アプリのファイルができ、Git なし指定なら .git がない",
         (wasm_dir / "CMakePresets.json").exists() and (wasm_dir / "CMakeLists.txt").exists()
         and (wasm_dir / "src/main.cpp").exists() and (wasm_dir / ".gitignore").exists()
         and not (wasm_dir / ".git").exists() and same(wasm_target, wasm_dir))

    if os.environ.get("EMSDK"):
        s = wasm_app.wait("WASM 構成", lambda s: s["build"]["state"] in ("ready", "failed") and s, 120)
        c.ok("WebAssembly の構成 (EMSDK あり)", s["build"]["state"] == "ready", s.get("problems"))
    else:
        print("INFO WebAssembly: EMSDK が設定されていない環境のため構成・ビルドを省略しました", flush=True)

    wasm_app.close(10)
    console_app.close(10)


try:
    c.step("new_project", run_flow)
finally:
    for a in reversed(managed_apps):
        a.kill()

c.finish()
