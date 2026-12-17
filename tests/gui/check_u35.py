"""U35: 同梱プラグイン web を、実物の Astro のプロジェクトで通す。
npm のスクリプトの一覧 → dev の実行 → 組み込みブラウザで開く → 保存で中身が変わる (HMR) → 停止、
build の構文エラーが問題の一覧に出る、.ts の型エラー、.mjs のデバッグ (現在のファイルをデバッグ)、終わった後に node が残らない。

要るもの: node、npm で入れ済みの Astro のプロジェクト (環境変数 PRESTO_ASTRO_SITE。なければ飛ばす)。
プロジェクトはテストの作業フォルダへ写して使う (node_modules は写さず、ジャンクションでつなぐ)。
ビルド先で試すときは tools/tsgo と tools/js-debug を使って data_dir/plugins/web を作る。
python tests/gui/check_u35.py --dir build-dev
"""
import ctypes
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

from guilib import ROOT, App, Checker, setup

exe, work = setup("u35")
c = Checker()
site_src = os.environ.get("PRESTO_ASTRO_SITE")
if not site_src or not (Path(site_src) / "node_modules" / "astro").exists() or not shutil.which("node"):
    print("飛ばす: PRESTO_ASTRO_SITE (npm install 済みの Astro のプロジェクト) か node がない")
    sys.exit(0)

site = work / "site"
shutil.copytree(site_src, site, ignore=shutil.ignore_patterns("node_modules", "dist", ".astro"))
subprocess.run(["cmd", "/c", "mklink", "/J", str(site / "node_modules"), str(Path(site_src) / "node_modules")], check=True, capture_output=True)
(site / "src/util.ts").write_text('export const n: number = "x";\n', "utf-8")
(site / "scripts").mkdir(exist_ok=True)
(site / "scripts/sum.mjs").write_text('let total = 0;\nfor (let i = 1; i <= 3; i++) {\n  total += i;\n}\nconsole.log("total", total);\n', "utf-8")
index = site / "src/pages/index.astro"
original = index.read_text("utf-8")

data = work / "data"
if not (exe.parent / "plugins" / "web" / "plugin.json").exists():
    web = data / "plugins" / "web"
    shutil.copytree(ROOT / "plugins/web", web)
    shutil.copytree(ROOT / "tools/tsgo/lib", web / "tsgo/lib")
    shutil.copytree(ROOT / "tools/js-debug", web / "js-debug")
    (web / "bin").mkdir(exist_ok=True)
    shutil.copy2(exe.parent / "node-launch.exe", web / "bin/node-launch.exe")


def node_children(pid):
    """自分が起動した PrestoIDE の子孫の node.exe の PID。"""
    out = subprocess.run(["powershell", "-NoProfile", "-Command",
                          "Get-CimInstance Win32_Process | Select-Object ProcessId,ParentProcessId,Name | ConvertTo-Json"],
                         capture_output=True, text=True).stdout
    procs = json.loads(out)
    kids, todo = set(), [pid]
    while todo:
        p = todo.pop()
        for x in procs:
            if x["ParentProcessId"] == p and x["ProcessId"] not in kids:
                kids.add(x["ProcessId"])
                todo.append(x["ProcessId"])
    return [x["ProcessId"] for x in procs if x["ProcessId"] in kids and (x["Name"] or "").lower() == "node.exe"]


# Astro は AI の道具の中で動いていると見ると、ログを JSON で出す。利用者の普段の動きで試すため、その印の環境変数を外す
plain_env = {k: None for k in os.environ if k.upper().startswith(("CLAUDE", "AI_AGENT", "CODEX", "CURSOR_AGENT", "GEMINI_CLI"))}

with App(exe, data, site, shots=work, extra_env=plain_env) as app:
    s = app.wait("npm のスクリプトが並ぶ", lambda st: "plugin:web/dev" in st.get("plugin", {}).get("targets", []) and st, 30)
    c.ok("dev / build / preview", {"plugin:web/dev", "plugin:web/build", "plugin:web/preview"} <= set(s["plugin"]["targets"]), s["plugin"]["targets"])

    # ---- dev とブラウザと HMR ----
    app.ask("choose", combo="target", id="plugin:web/dev")
    app.command("build.run")
    s = app.wait("開発サーバーの URL", lambda st: st["build"]["run"].get("url", "").startswith("http://localhost:") and st, 90)
    url = s["build"]["run"]["url"]
    c.ok("URL を拾う", True, url)
    app.command("build.openUrl")
    s = app.wait("ブラウザで開く", lambda st: st["browser"]["open"] and st["browser"]["title"] == "Astro" and st, 40)
    c.ok("組み込みブラウザにページ", s["browser"]["url"].startswith(url.rstrip("/")), s["browser"])
    index.write_text(original.replace("<title>Astro</title>", "<title>PrestoHMR</title>"), "utf-8")
    s = app.wait("保存で変わる (HMR)", lambda st: st["browser"]["title"] == "PrestoHMR" and st, 40)
    c.ok("HMR", True)
    app.shot("astro-dev")
    app.command("build.stop")
    app.wait("dev が止まる", lambda st: not st["build"]["run"]["running"] and st, 20)

    # ---- build の構文エラー ----
    index.write_text("---\nconst n = ;\n---\n<html><body><h1>{n}</h1></body></html>\n", "utf-8")
    app.ask("choose", combo="target", id="plugin:web/build")
    app.command("build.run")

    def build_problem(st):
        return [p for p in st["code"]["problems"] if p["build"] and p["file"].replace("\\", "/").endswith("src/pages/index.astro")]

    s = app.wait("構文エラーが問題に出る", lambda st: build_problem(st) and not st["build"]["run"]["running"] and st, 120)
    p = build_problem(s)[0]
    c.ok("2 行目と内容", p["line"] == 2 and "Unexpected" in p["message"], p)
    app.shot("astro-build-error")
    index.write_text(original, "utf-8")

    # ---- .ts の型エラー ----
    app.open(site / "src/util.ts", 0, 0)
    s = app.wait("型エラー", lambda st: [p for p in st["code"]["problems"] if not p["build"] and "assignable" in p["message"]] and st, 60)
    c.ok("TypeScript の型エラー", True)

    # ---- .mjs のデバッグ ----
    app.open(site / "scripts/sum.mjs", 2, 0)
    app.ask("caret", line=2, col=2)
    app.key("Ctrl+F8")
    app.command("debug.startFile")
    s = app.wait("止まる", lambda st: st["debug"]["active"] and not st["debug"]["running"] and st["debug"]["frames"] and st, 90)
    c.ok("3 行目で止まる", s["marks"]["ExecLine"] == [2], s["marks"])
    c.ok("ブレークポイントは確認済み (親と子のつながりの答えを合わせる)", s["marks"]["Breakpoint"] == [2], s["marks"])
    app.shot("astro-debug")
    app.key("Ctrl+F8")
    app.command("debug.resume")
    app.wait("デバッグが終わる", lambda st: not st["debug"]["active"] and st, 60)
    c.ok("デバッグが終わる", True)

    pid = app.proc.pid
    left = node_children(pid)
    c.ok("node が残っていない", not left, left)

c.finish()
