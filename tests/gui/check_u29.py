"""U29: プラグインの左パネル (ActivityBar のアイコン、plugin.panel、一覧表示、実行・停止操作)。
python tests/gui/check_u29.py --dir build-dev
"""
import json
import shutil
import time

from guilib import App, Checker, make_project, setup


def find_runtime(st, name="hello"):
    for rt in st.get("plugin", {}).get("runtimes", []):
        if rt.get("name") == name:
            return rt
    return None


def find_row(st, name="hello", command_id=""):
    for row in st.get("plugin", {}).get("rows", []):
        if row.get("name") == name and row.get("commandId", "") == command_id:
            return row
    return None


exe, work = setup("u29")
c = Checker()
proj = make_project(work / "proj")
data_dir = work / "data"

# ビルドされた plugin_hello.exe を探して data_dir/plugins/hello/bin/ へ配置する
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
        ],
    }, ensure_ascii=False, indent=2),
    encoding="utf-8",
)


def run_checks(app):
    st0 = app.wait("起動完了", lambda s: "plugin" in s and s["plugin"] is not None and s, 10)

    # 1. アイコン列に "plugins" があること
    bar_ids = [b["id"] for b in st0.get("bar", [])]
    c.ok("左バーに plugins アイコンがある", "plugins" in bar_ids, bar_ids)

    # 2. アイコン列の「プラグイン」を押すと左パネル "plugins" が開き、もう一度押すと閉じること
    app.ask("bar", id="plugins")
    app.wait("アイコンでプラグインパネルが開く", lambda s: s["left"] == "plugins" and s, 5)
    app.ask("bar", id="plugins")
    st_closed = app.wait("アイコンをもう一度押すと閉じる", lambda s: s["left"] == "" and s, 5)
    c.ok("アイコンで開き、もう一度押すと閉じる", st_closed["left"] == "")

    # plugin.panel (≡ メニュー) でも開くこと
    app.command("plugin.panel")
    st_panel = app.wait(
        "プラグインパネルが開く",
        lambda s: s["left"] == "plugins"
        and any(b["id"] == "plugins" and b.get("active") for b in s.get("bar", []))
        and s,
        10,
    )
    time.sleep(0.2)
    app.shot("plugins_panel")

    # 3. 一覧に hello の行と、その下に show / refresh のコマンド行があること
    hello_row = find_row(st_panel, "hello", "")
    show_row = find_row(st_panel, "hello", "show")
    refresh_row = find_row(st_panel, "hello", "refresh")
    c.ok(
        "hello の行があり detail に利用者・停止中がある",
        hello_row is not None
        and hello_row.get("depth") == 0
        and "利用者" in hello_row.get("detail", "")
        and "停止中" in hello_row.get("detail", ""),
        hello_row,
    )
    c.ok(
        "hello の下に show / refresh のコマンド行がある",
        show_row is not None
        and show_row.get("depth") == 1
        and show_row.get("detail") == "plugin.hello.show"
        and refresh_row is not None
        and refresh_row.get("depth") == 1
        and refresh_row.get("detail") == "plugin.hello.refresh",
        {"show": show_row, "refresh": refresh_row},
    )

    # 4. hello の show の行を選んで「実行」→ タブに埋め込まれ detail が「実行中」になること
    app.ask("plugin", action="select", name="hello", commandId="show")
    press_run = app.ask("plugin", action="press", id="run")
    c.ok("実行ボタンを押せる", bool(press_run.get("ok")), press_run)

    st_run = app.wait(
        "hello が起動してタブに埋め込まれ、実行中表示になる",
        lambda s: (rt := find_runtime(s, "hello"))
        and rt.get("running")
        and rt.get("tab", {}).get("state") == "attached"
        and (row := find_row(s, "hello", ""))
        and "実行中" in row.get("detail", "")
        and s,
        15,
    )
    c.ok("実行後に detail が実行中になる", "実行中" in find_row(st_run, "hello", "")["detail"])
    time.sleep(0.3)
    app.shot("plugins_panel_running")

    # 5. 「停止」→ 止まり、detail が「停止中」に戻ること
    press_stop = app.ask("plugin", action="press", id="stop")
    c.ok("停止ボタンを押せる", bool(press_stop.get("ok")), press_stop)

    st_stop = app.wait(
        "hello が停止して停止中表示に戻る",
        lambda s: (rt := find_runtime(s, "hello"))
        and not rt.get("running")
        and (row := find_row(s, "hello", ""))
        and "停止中" in row.get("detail", "")
        and s,
        10,
    )
    c.ok("停止後に detail が停止中に戻る", "停止中" in find_row(st_stop, "hello", "")["detail"])


with App(exe, data_dir, proj, shots=work) as app:
    c.step("plugin_panel", lambda: run_checks(app))
c.finish()
