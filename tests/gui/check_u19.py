"""U19: 自前のプロジェクト テンプレート (今のフォルダーをテンプレートとして保存し、「新しいプロジェクト…」から作って構成・ビルド・実行)。
python tests/gui/check_u19.py --dir build-dev
"""
import json
import time
from ctypes import wintypes
from pathlib import Path

from guilib import App, Checker, kernel32, setup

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


exe, work = setup("u19")
c = Checker()
projects_dir = work / "projects"
projects_dir.mkdir(parents=True, exist_ok=True)
data_dir = work / "data"

managed_apps = []


def run_flow():
    # 1) ようこそ画面で project.saveTemplate が無効であることを確認し、コンソール アプリを作る
    welcome_app = App(exe, data_dir, shots=work)
    managed_apps.append(welcome_app)
    welcome_app.wait("ようこそ画面", lambda s: s["startupMs"] >= 0 and s["welcome"], 10)

    m = welcome_app.ask("menu")
    file_menu = next((i.get("children", []) for i in m["items"] if i["text"] == "ファイル"), [])
    ids = [ch["id"] for ch in file_menu]
    c.ok("≡ メニューの「ファイル」で project.saveTemplate が project.new の下にある",
         "project.new" in ids and "project.saveTemplate" in ids and ids.index("project.saveTemplate") == ids.index("project.new") + 1,
         ids)
    save_item = next((ch for ch in file_menu if ch["id"] == "project.saveTemplate"), None)
    c.ok("ようこそ画面では project.saveTemplate が無効", save_item is not None and save_item["enabled"] is False, save_item)
    c.ok("分類なしのコマンドがない", m["unclassified"] == [], m["unclassified"])

    marker = data_dir / "test-launched.json"
    marker.unlink(missing_ok=True)
    welcome_app.ask("nextFolderDialog", path=str(projects_dir))
    welcome_app.command("project.new")
    welcome_app.wait("プリセット選択", lambda s: s["pick"] and s["pick"]["visible"], 5)
    welcome_app.key("Enter")  # コンソール アプリ
    welcome_app.wait("名前入力", lambda s: s["dialog"], 5)
    welcome_app.type("orig_app")
    welcome_app.key("Enter")
    welcome_app.wait("作成の確認", lambda s: s["dialog"] and len(s["dialog"]["buttons"]) == 3, 5)
    welcome_app.ask("dialog", button=0)

    orig_app, launched_target = attach_launched(data_dir, work, timeout=20)
    managed_apps.append(orig_app)
    welcome_app.proc.wait(10)

    orig_dir = projects_dir / "orig_app"
    c.ok("元のコンソール アプリが開く", same(launched_target, orig_dir))
    orig_app.wait("元のプロジェクト起動", lambda s: s["startupMs"] >= 0 and not s["welcome"], 10)

    # README.md を足して説明の読み取りも試す
    (orig_dir / "README.md").write_text("# orig_app\n\nカスタム コンソール用のひな形\n", encoding="utf-8")

    # 2) 開いたウィンドウで project.saveTemplate を実行して保存
    m2 = orig_app.ask("menu")
    file_menu2 = next((i.get("children", []) for i in m2["items"] if i["text"] == "ファイル"), [])
    save_item2 = next((ch for ch in file_menu2 if ch["id"] == "project.saveTemplate"), None)
    c.ok("フォルダーを開いたウィンドウでは project.saveTemplate が有効", save_item2 is not None and save_item2["enabled"] is True, save_item2)

    orig_app.command("project.saveTemplate")
    orig_app.wait("テンプレート名入力", lambda s: s["dialog"] and "テンプレート名" in s["dialog"]["title"], 5)
    orig_app.type("my_console_tmpl")
    orig_app.key("Enter")

    confirm = orig_app.wait("保存確認", lambda s: s["dialog"] and s["dialog"]["title"] == "テンプレートとして保存" and s["dialog"], 15)
    c.ok("保存確認に置き換え件数と {{name}} が出る",
         "個のファイルで「orig_app」を {{name}} に置き換えます" in confirm["detail"], confirm)
    orig_app.ask("dialog", button=0)  # 保存

    notice = orig_app.wait("保存完了の帯", lambda s: next((n for n in s["notices"] if n["id"] == "save-template"), None), 15)
    c.ok("帯で保存完了を知らせる", "テンプレート「my_console_tmpl」を保存しました" in notice["text"], notice)
    orig_app.shot("saved_notice")

    tmpl_dir = data_dir / "templates" / "my_console_tmpl"
    c.ok("templates フォルダーに保存され、{{name}} に置き換わっている",
         (tmpl_dir / "CMakeLists.txt").exists()
         and "project({{name}}" in (tmpl_dir / "CMakeLists.txt").read_text("utf-8")
         and "Hello, {{name}}!" in (tmpl_dir / "src/main.cpp").read_text("utf-8")
         and not (tmpl_dir / ".git").exists(),
         list(p.name for p in tmpl_dir.iterdir()) if tmpl_dir.exists() else "missing")

    # 3) 「新しいプロジェクト…」の一覧に自前テンプレートと「テンプレートのフォルダーを開く…」が並ぶことを確認し、別名で作成
    marker.unlink(missing_ok=True)
    orig_app.ask("nextFolderDialog", path=str(projects_dir))
    orig_app.command("project.new")
    pick = orig_app.wait("自前テンプレート一覧", lambda s: s["pick"] and s["pick"]["visible"] and s["pick"], 5)
    vis = pick["visible"]
    c.ok("同梱 3 つの後に自前テンプレート、最後に「テンプレートのフォルダーを開く…」が並ぶ",
         len(vis) == 5 and "my_console_tmpl" in vis[3] and "テンプレートのフォルダーを開く…" in vis[4], vis)
    orig_app.shot("pick_with_user_template")

    # 自前テンプレート (index 3) を選ぶ。最後の「テンプレートのフォルダーを開く…」は押さない
    orig_app.key("Down")
    orig_app.key("Down")
    orig_app.key("Down")
    orig_app.key("Enter")

    orig_app.wait("複製プロジェクト名入力", lambda s: s["dialog"], 5)
    orig_app.type("cloned_app")
    orig_app.key("Enter")
    confirm2 = orig_app.wait("複製プロジェクト確認", lambda s: s["dialog"] and len(s["dialog"]["buttons"]) == 3 and s["dialog"], 5)
    c.ok("確認ダイアログに自前テンプレート名が出る", "my_console_tmpl" in confirm2["detail"], confirm2)
    orig_app.ask("dialog", button=0)

    cloned_app, cloned_target = attach_launched(data_dir, work, timeout=20)
    managed_apps.append(cloned_app)
    cloned_dir = projects_dir / "cloned_app"
    c.ok("自前テンプレートから別名で作られ、名前が置き換わっている",
         same(cloned_target, cloned_dir)
         and (cloned_dir / "CMakeLists.txt").exists()
         and "project(cloned_app" in (cloned_dir / "CMakeLists.txt").read_text("utf-8")
         and "Hello, cloned_app!" in (cloned_dir / "src/main.cpp").read_text("utf-8")
         and (cloned_dir / ".git").exists())

    s = cloned_app.wait("複製プロジェクト構成", lambda s: s["build"]["state"] in ("ready", "failed") and s, 120)
    c.ok("自前テンプレートから作ったプロジェクトの構成に成功", s["build"]["state"] == "ready", s.get("problems"))
    c.ok("ターゲット cloned_app が選ばれる", s["target"]["selected"] == "cloned_app", s["target"])

    cloned_app.key("Shift+F10")
    run_text = cloned_app.wait("複製プロジェクト実行", lambda s: "Hello, cloned_app!" in s["build"]["run"]["text"] and s["build"]["run"]["text"], 120)
    cloned_app.wait("複製プロジェクト終了", lambda s: not s["build"]["run"]["running"] and "終了コード 0" in s["build"]["run"]["text"], 15)
    c.ok("自前テンプレートから作ったプロジェクトのビルドと実行が通る", "Hello, cloned_app!" in run_text, run_text[-160:])

    cloned_app.close(10)
    orig_app.close(10)


try:
    c.step("user_template", run_flow)
finally:
    for a in reversed(managed_apps):
        a.kill()

c.finish()
