"""U21: 日本語・英語の切り替え (view.language の切り替えと再起動、state.json 保存、probe の --lang)。
python tests/gui/check_u21.py --dir build-dev
"""
import json
import os
import subprocess
import time
from ctypes import wintypes
from pathlib import Path

from guilib import App, Checker, kernel32, make_project, setup

kernel32.TerminateProcess.argtypes = [wintypes.HANDLE, wintypes.UINT]
kernel32.TerminateProcess.restype = wintypes.BOOL
kernel32.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
kernel32.WaitForSingleObject.restype = wintypes.DWORD


def pid_alive(pid):
    h = kernel32.OpenProcess(0x100000, False, pid)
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


def find_menu_item(items, command_id):
    for item in items:
        if item.get("id") == command_id:
            return item
        found = find_menu_item(item.get("children", []), command_id)
        if found:
            return found
    return None


def has_japanese(text):
    for ch in text:
        cp = ord(ch)
        if (0x3000 <= cp <= 0x303F or  # CJK 句読点
                0x3040 <= cp <= 0x309F or  # ひらがな
                0x30A0 <= cp <= 0x30FF or  # カタカナ
                0x4E00 <= cp <= 0x9FFF or  # 漢字
                0xFF01 <= cp <= 0xFF60):  # 全角記号
            return True
    return False


def collect_menu_texts(items, prefix=""):
    out = []
    for item in items:
        text = item.get("text", "")
        if text:
            label = f"{prefix}/{text}" if prefix else text
            out.append((label, text))
        children = item.get("children", [])
        if children:
            out.extend(collect_menu_texts(children, f"{prefix}/{text}" if prefix else text))
    return out


def find_japanese(pairs, allowed=()):
    allowed_set = set(allowed)
    return [(k, v) for k, v in pairs if v and v not in allowed_set and has_japanese(v)]


exe, work = setup("u21")
c = Checker()


def plugin_texts():
    """同梱プラグインが自分で付けた名前 (本体は訳せない)。メニューとパレットでは「プラグイン名: コマンド名」になる。"""
    out = set()
    for manifest in (exe.parent / "plugins").glob("*/plugin.json"):
        try:
            m = json.loads(manifest.read_text("utf-8"))
        except (OSError, ValueError):
            continue
        out.add(m.get("title", ""))
        out.update(f"{m.get('title', '')}: {cmd.get('title', '')}" for cmd in m.get("commands", []))
    return out


data_dir = work / "data"
data_dir.mkdir(parents=True, exist_ok=True)
proj = make_project(work / "proj")
managed_apps = []


def step_switch_language():
    # 初期状態を日本語にして環境変数なしで起動
    (data_dir / "state.json").write_text(json.dumps({"language": "ja"}), "utf-8")
    app = App(exe, data_dir, proj, shots=work, extra_env={"CPP_EDITOR_LANG": None})
    managed_apps.append(app)
    s0 = app.wait("日本語で起動", lambda s: s["startupMs"] >= 0 and s, 10)
    c.ok("初期起動が日本語", s0.get("language") == "ja", s0.get("language"))

    menu_ja = app.ask("menu")
    c.ok("分類なしのコマンドがない", menu_ja["unclassified"] == [], menu_ja["unclassified"])
    lang_item_ja = find_menu_item(menu_ja["items"], "view.language")
    c.ok("≡ → 表示 に view.language (日本語) がある",
         lang_item_ja is not None and lang_item_ja["text"] == "表示言語を変更…", lang_item_ja)

    # view.language から English を選んで再起動
    marker = data_dir / "test-launched.json"
    marker.unlink(missing_ok=True)
    app.command("view.language")
    pick = app.wait("言語選択一覧", lambda s: s["pick"] and s["pick"]["visible"] and s["pick"], 5)
    c.ok("言語選択に 日本語 と English が出る", pick["visible"] == ["日本語", "English"], pick["visible"])

    app.key("Down")
    app.key("Enter")
    dlg = app.wait("再起動確認ダイアログ", lambda s: s["dialog"] and s["dialog"], 5)
    c.ok("再起動の確認ダイアログが出る",
         dlg["title"] == "表示言語を変更" and len(dlg["buttons"]) == 2 and dlg["buttons"][0] == "再起動", dlg)

    app.ask("dialog", button=0)
    en_app, target = attach_launched(data_dir, work, timeout=15)
    managed_apps.append(en_app)
    app.proc.wait(10)

    s_en = en_app.wait("英語で再起動", lambda s: s["startupMs"] >= 0 and s, 10)
    c.ok("再起動後に英語へ切り替わる", s_en.get("language") == "en", s_en.get("language"))
    c.ok("再起動後も同じフォルダーが開く", Path(target).resolve() == proj.resolve(), target)

    menu_en = en_app.ask("menu")
    lang_item_en = find_menu_item(menu_en["items"], "view.language")
    c.ok("英語モードで view.language の文言が英語になる",
         lang_item_en is not None and lang_item_en["text"] == "Configure Display Language…", lang_item_en)

    saved = json.loads((data_dir / "state.json").read_text("utf-8"))
    c.ok("state.json に language=en が残る", saved.get("language") == "en", saved.get("language"))

    en_app.shot("after_switch_en")
    c.ok("英語のウィンドウを閉じる", en_app.close(10) == 0)

    # 環境変数なしで再起動しても英語のまま
    again = App(exe, data_dir, proj, shots=work, extra_env={"CPP_EDITOR_LANG": None})
    managed_apps.append(again)
    s_again = again.wait("state.json から英語復元", lambda s: s["startupMs"] >= 0 and s, 10)
    c.ok("state.json の language=en が次回起動でも効く", s_again.get("language") == "en", s_again.get("language"))
    again.close(10)

    # 環境変数 CPP_EDITOR_LANG=ja が state.json より優先される
    override = App(exe, data_dir, proj, shots=work, extra_env={"CPP_EDITOR_LANG": "ja"})
    managed_apps.append(override)
    s_ov = override.wait("環境変数優先", lambda s: s["startupMs"] >= 0 and s, 10)
    c.ok("CPP_EDITOR_LANG=ja が state.json より優先される", s_ov.get("language") == "ja", s_ov.get("language"))
    override.close(10)


def step_probe_lang():
    probe = exe.parent / "probe.exe"
    c.ok("probe.exe が存在する", probe.exists(), str(probe))
    if not probe.exists():
        return
    env = dict(os.environ, CPP_EDITOR_DATA=str(data_dir))
    env.pop("CPP_EDITOR_LANG", None)

    r_en = subprocess.run([str(probe), "--lang", "en"], capture_output=True, text=True, encoding="utf-8", env=env, timeout=15)
    c.ok("probe --lang en の使い方が英語", r_en.returncode == 2 and "Usage:" in r_en.stderr and "--lang ja|en" in r_en.stderr,
         r_en.stderr[:200])

    r_ja = subprocess.run([str(probe), "--lang", "ja"], capture_output=True, text=True, encoding="utf-8", env=env, timeout=15)
    c.ok("probe --lang ja の使い方が日本語", r_ja.returncode == 2 and "使い方:" in r_ja.stderr and "--lang ja|en" in r_ja.stderr,
         r_ja.stderr[:200])

    missing = work / "no_such_dir"
    r_err_en = subprocess.run([str(probe), "--lang", "en", "errors", str(missing)],
                              capture_output=True, text=True, encoding="utf-8", env=env, timeout=15)
    c.ok("probe --lang en errors のエラーが英語", r_err_en.returncode == 2 and "Not found:" in r_err_en.stderr,
         r_err_en.stderr.strip())

    r_err_ja = subprocess.run([str(probe), "--lang", "ja", "errors", str(missing)],
                              capture_output=True, text=True, encoding="utf-8", env=env, timeout=15)
    c.ok("probe --lang ja errors のエラーが日本語", r_err_ja.returncode == 2 and "見つかりません:" in r_err_ja.stderr,
         r_err_ja.stderr.strip())


def step_english_ui():
    # 1. ようこそ画面 (CPP_EDITOR_LANG=en)
    welcome_data = work / "data_en_welcome"
    welcome_data.mkdir(parents=True, exist_ok=True)
    (welcome_data / "state.json").write_text(
        json.dumps({"language": "ja", "lastClosed": "", "recent": [str(proj)]}), "utf-8"
    )
    w_app = App(exe, welcome_data, shots=work, extra_env={"CPP_EDITOR_LANG": "en"})
    managed_apps.append(w_app)
    sw = w_app.wait("英語ようこそ画面", lambda s: s["startupMs"] >= 0 and s.get("welcome") and s, 10)
    c.ok("ようこそ画面が英語で起動", sw.get("language") == "en", sw.get("language"))
    w_app.shot("en_welcome")

    ws = sw.get("welcomeState", {})
    welcome_pairs = [
        ("welcome.subtitle", ws.get("subtitle", "")),
        ("welcome.startHeading", ws.get("startHeading", "")),
        ("welcome.recentHeading", ws.get("recentHeading", "")),
        ("welcome.emptyHint", ws.get("emptyHint", "")),
    ]
    for i, a in enumerate(ws.get("actions", [])):
        welcome_pairs.append((f"welcome.actions[{i}]", a.get("label", "")))
    if ws.get("more"):
        welcome_pairs.append(("welcome.more", ws["more"].get("label", "")))
    for i, t in enumerate(sw.get("toolbar", [])):
        welcome_pairs.append((f"welcome.toolbar[{i}]", t.get("text", "")))
    st = sw.get("status", {})
    for k in ("project", "clangd", "debug", "git", "position", "encoding", "eol"):
        welcome_pairs.append((f"welcome.status.{k}", st.get(k, "")))
    bad_welcome = find_japanese(welcome_pairs)
    c.ok("ようこそ画面に日本語が残っていない", bad_welcome == [], bad_welcome)
    c.ok("ようこそ画面の主要見出しが英語",
         ws.get("startHeading") == "Start" and ws.get("recentHeading") == "Recent"
         and ws.get("more", {}).get("label") == "More…", ws)
    c.ok("英語ようこそ画面を閉じる", w_app.close(10) == 0)

    # 2. プロジェクトを開いた画面 (CPP_EDITOR_LANG=en)
    proj_data = work / "data_en_proj"
    proj_data.mkdir(parents=True, exist_ok=True)
    p_app = App(exe, proj_data, proj, shots=work, extra_env={"CPP_EDITOR_LANG": "en"})
    managed_apps.append(p_app)
    p_app.wait("英語プロジェクト起動", lambda s: s["startupMs"] >= 0 and s, 10)
    p_app.wait("英語プロジェクト構成完了",
               lambda s: s.get("build", {}).get("state") in ("ready", "failed") and s, 30)
    p_app.open(proj / "src" / "main.cpp")
    p_app.command("panel.problems")
    sp = p_app.wait("底面パネル表示", lambda s: s.get("panel") == "problems" and s, 10)
    p_app.shot("en_project")

    ui_pairs = []
    for i, item in enumerate(sp.get("toolbar", [])):
        ui_pairs.append((f"toolbar[{i}]({item.get('command', item.get('kind', ''))})", item.get("text", "")))
    for item in sp.get("bar", []):
        ui_pairs.append((f"bar.{item.get('id', '')}", item.get("title", "")))
    for item in sp.get("leftPanels", []):
        ui_pairs.append((f"left.{item.get('id', '')}.title", item.get("title", "")))
        ui_pairs.append((f"left.{item.get('id', '')}.badge", item.get("badge", "")))
    for item in sp.get("panels", []):
        ui_pairs.append((f"panel.{item.get('id', '')}.title", item.get("title", "")))
        ui_pairs.append((f"panel.{item.get('id', '')}.badge", item.get("badge", "")))
    st = sp.get("status", {})
    for k in ("project", "clangd", "debug", "git", "position", "encoding", "eol"):
        ui_pairs.append((f"status.{k}", st.get(k, "")))
    panel_menu = p_app.ask("panelMenu")
    for i, item in enumerate(panel_menu.get("items", [])):
        ui_pairs.append((f"panelMenu[{i}]", item.get("text", "")))

    bad_ui = find_japanese(ui_pairs)
    c.ok("プロジェクト画面 (ツールバー/左パネル/底面タブ/状態バー) に日本語が残っていない", bad_ui == [], bad_ui)

    # 3. 「≡」メニューの全項目
    menu_en = p_app.ask("menu")
    menu_pairs = collect_menu_texts(menu_en.get("items", []))
    bad_menu = find_japanese(menu_pairs, plugin_texts())
    c.ok("≡ メニューの全項目に日本語が残っていない", len(menu_pairs) > 50 and bad_menu == [],
         bad_menu or f"{len(menu_pairs)} items")
    top_groups = [item.get("text", "") for item in menu_en.get("items", []) if item.get("children")]
    c.ok("≡ メニューのグループ名が英語",
         top_groups == ["File", "Edit", "Go", "Code", "View", "Build", "Debug", "Source Control", "AI", "Plugins"], top_groups)

    # 4. コマンドパレットの全項目
    p_app.command("app.commands")
    pick_cmd = p_app.wait("コマンドパレット表示", lambda s: s["pick"] and s["pick"]["visible"] and s["pick"], 5)
    time.sleep(0.5)  # 一覧が描き終わる前に撮ると真っ黒になる
    popups = [h for h, _ in p_app.windows() if h != p_app.hwnd]
    p_app.shot("en_command_palette", hwnd=popups[0] if popups else None)
    cmd_pairs = [(f"pick[{i}]", text) for i, text in enumerate(pick_cmd["visible"])]
    bad_cmd = find_japanese(cmd_pairs, plugin_texts())
    c.ok("コマンド パレットの一覧に日本語が残っていない", len(cmd_pairs) > 20 and bad_cmd == [],
         bad_cmd or f"{len(cmd_pairs)} items")
    p_app.key("Esc")
    p_app.wait("コマンドパレットを閉じる", lambda s: not s["pick"], 5)

    # 例外: 言語選択には「日本語」が残る
    p_app.command("view.language")
    pick_lang = p_app.wait("英語モードで言語選択", lambda s: s["pick"] and s["pick"]["visible"] and s["pick"], 5)
    bad_lang = find_japanese([(f"lang[{i}]", t) for i, t in enumerate(pick_lang["visible"])], allowed=("日本語",))
    c.ok("言語選択は「日本語」だけが例外", pick_lang["visible"] == ["日本語", "English"] and bad_lang == [],
         pick_lang["visible"])
    p_app.key("Esc")
    c.ok("英語プロジェクトウィンドウを閉じる", p_app.close(10) == 0)


try:
    c.step("switch_language", step_switch_language)
    c.step("probe_lang", step_probe_lang)
    c.step("english_ui", step_english_ui)
finally:
    for a in reversed(managed_apps):
        a.kill()

c.finish()
