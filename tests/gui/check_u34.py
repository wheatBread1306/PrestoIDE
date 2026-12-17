"""U34: プラグインのデバッガー (JavaScript / vscode-js-debug)。
python tests/gui/check_u34.py --dir build-dev
"""
import json
import shutil
import sys
from pathlib import Path

from guilib import App, Checker, line_of, setup

repo_root = Path(__file__).resolve().parents[2]
js_debug = repo_root / "tools" / "js-debug" / "src" / "dapDebugServer.js"

if not shutil.which("node"):
    print("node が PATH にないためスキップします")
    sys.exit(0)
if not js_debug.exists():
    print(f"{js_debug} がないためスキップします")
    sys.exit(0)

exe, work = setup("u34")
c = Checker()

proj = work / "app"
proj.mkdir(parents=True, exist_ok=True)
app_js = proj / "app.js"
app_js.write_text(
    'let total = 0;\n'
    'for (let i = 1; i <= 3; i++) {\n'
    '  total += i;\n'
    '}\n'
    'console.log("total", total);\n',
    "utf-8",
)
LOOP = line_of(app_js.read_text("utf-8"), "total += i;")

data = work / "data"
plugin_dir = data / "plugins" / "js"
plugin_dir.mkdir(parents=True, exist_ok=True)
(plugin_dir / "bin").mkdir(exist_ok=True)
shutil.copy2(exe.parent / "node-launch.exe", plugin_dir / "bin/node-launch.exe")
(plugin_dir / "plugin.json").write_text(
    json.dumps(
        {
            "name": "js",
            "title": "JavaScript",
            "debuggers": [
                {
                    "type": "pwa-node",
                    "languages": ["javascript"],
                    "transport": "tcp",
                    "command": ["{plugin}/bin/node-launch.exe", js_debug.as_posix(), "{port}", "127.0.0.1"],
                    "launch": {
                        "type": "pwa-node",
                        "request": "launch",
                        "name": "{file}",
                        "program": "{file}",
                        "cwd": "{folder}",
                        "console": "internalConsole",
                        "outputCapture": "std",
                    },
                }
            ],
        },
        ensure_ascii=False,
    ),
    "utf-8",
)


def stopped(app, what, cond=lambda d: True, timeout=60):
    def check(s):
        d = s["debug"]
        return d["active"] and not d["running"] and d["frames"] and cond(d) and s
    return app.wait(what, check, timeout)


def values(s, start):
    return [v for v in s["debug"]["variables"] if v.startswith(start)]


with App(exe, data, proj, shots=work) as app:
    def run_js_debug():
        app.open(app_js, LOOP, 0)
        app.key("Ctrl+F8")
        app.wait("ブレークポイントの印", lambda s: s["marks"]["Breakpoint"] == [LOOP], 15)
        app.key("Shift+F9")

        s = stopped(app, "止まる", timeout=60)
        c.ok("止まった行が 3 行目", s["marks"]["ExecLine"] == [LOOP], s["marks"]["ExecLine"])
        c.ok("逆アセンブルが開いていない", s["side"] != "debug" and s["debug"]["disasm"]["rows"] == 0, (s["side"], s["debug"]["disasm"]))

        app.wait("変数 i = 1", lambda st: values(st, "i = 1"), 20)
        app.shot("js-stopped")

        g = app.state()["debug"]["generation"]
        app.key("F8")
        stopped(app, "ステップオーバー", lambda d: d["generation"] > g, timeout=30)

        g = app.state()["debug"]["generation"]
        app.command("debug.resume")
        stopped(app, "続行してもう一度止まる", lambda d: d["generation"] > g and d["frames"][0]["line"] - 1 == LOOP, timeout=30)
        app.wait("変数 i = 2", lambda st: values(st, "i = 2"), 20)

        app.open(app_js, LOOP, 0)
        app.key("Ctrl+F8")
        app.command("debug.resume")
        s = app.wait("終わる", lambda st: not st["debug"]["active"] and st, 30)
        c.ok("debug.active が false", not s["debug"]["active"], s["debug"])
        c.ok("出力に total 6", "total 6" in s["debug"]["output"], s["debug"]["output"][-300:])

    c.step("js_debug", run_js_debug)
    c.step("閉じる", lambda: app.close(10))

c.finish()
