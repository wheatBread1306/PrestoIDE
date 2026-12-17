"""U37: 同梱プラグイン python を、小さな Python のプロジェクト (.venv なし) で通す。
ty の型エラー → [project.scripts] の実行 → 例外の場所が問題の一覧に出る → debugpy で止まって変数が見える。
要るもの: Python (PATH か py ランチャー)。なければ飛ばす。ビルド先で試すときは tools/ty、tools/ruff、
tools/debugpy と、ビルドした python-launch.exe を使って data_dir/plugins/python を作る。
python tests/gui/check_u37.py --dir build-dev
"""
import shutil
import subprocess
import sys

from guilib import ROOT, App, Checker, line_of, setup

exe, work = setup("u37")
c = Checker()

launcher = exe.parent / "python-launch.exe"
if not launcher.exists() or not all((ROOT / "tools" / n).exists() for n in ("ty/ty.exe", "ruff/ruff.exe", "debugpy/debugpy")):
    print("飛ばす: python-launch.exe か tools/ty、tools/ruff、tools/debugpy がない")
    sys.exit(0)
probe = subprocess.run([str(launcher), "-c", "print(1)"], capture_output=True, text=True)
if probe.returncode != 0:
    print("飛ばす: Python が見つからない")
    sys.exit(0)

proj = work / "app"
(proj / "demo").mkdir(parents=True)
(proj / "pyproject.toml").write_text(
    '[project]\nname = "demo"\nversion = "0.1.0"\n\n[project.scripts]\nhello = "demo.cli:main"\nboom = "demo.cli:boom"\n', "utf-8")
(proj / "demo/__init__.py").write_text("", "utf-8")
cli = proj / "demo/cli.py"
cli.write_text('def main():\n    print("hello from demo")\n    return 0\n\n\ndef boom():\n    raise ValueError("kaboom")\n', "utf-8")
(proj / "typed.py").write_text('x: int = "not an int"\n', "utf-8")
loop = proj / "loop.py"
loop.write_text('total = 0\nfor i in range(1, 4):\n    total += i\nprint("total", total)\n', "utf-8")
LOOP = line_of(loop.read_text("utf-8"), "total += i")
BOOM = line_of(cli.read_text("utf-8"), 'raise ValueError')

data = work / "data"
py = data / "plugins" / "python"
shutil.copytree(ROOT / "plugins/python", py, ignore=shutil.ignore_patterns("licenses"))
(py / "bin").mkdir()
shutil.copy2(launcher, py / "bin/python-launch.exe")
shutil.copy2(ROOT / "tools/ty/ty.exe", py / "bin/ty.exe")
shutil.copy2(ROOT / "tools/ruff/ruff.exe", py / "bin/ruff.exe")
shutil.copytree(ROOT / "tools/debugpy", py / "lib")


def stopped(app, what, cond=lambda d: True, timeout=60):
    def check(s):
        d = s["debug"]
        return d["active"] and not d["running"] and d["frames"] and cond(d) and s
    return app.wait(what, check, timeout)


with App(exe, data, proj, shots=work) as app:
    def targets():
        s = app.wait("実行の対象が並ぶ", lambda st: "plugin:python/hello" in st.get("plugin", {}).get("targets", []) and st, 30)
        t = set(s["plugin"]["targets"])
        c.ok("hello / boom / ruff", {"plugin:python/hello", "plugin:python/boom", "plugin:python/ruff check"} <= t, sorted(t))

    def diagnostics():
        app.open(proj / "typed.py", 0, 0)
        s = app.wait("ty の型エラー", lambda st: [p for p in st["code"]["problems"] if not p["build"] and p["file"].replace("\\", "/").endswith("typed.py")] and st, 60)
        p = [p for p in s["code"]["problems"] if p["file"].replace("\\", "/").endswith("typed.py")][0]
        c.ok("1 行目の型エラー", p["line"] == 1, p)
        app.shot("python-diagnostics")

    def run_script():
        app.ask("choose", combo="target", id="plugin:python/hello")
        app.command("build.run")
        s = app.wait("hello の出力", lambda st: "hello from demo" in st["build"]["run"]["text"] and st, 60)
        c.ok("実行できる", True, s["build"]["run"]["text"][-200:])
        app.shot("python-run")
        app.wait("終わる", lambda st: not st["build"]["run"]["running"] and st, 20)

    def traceback_problem():
        app.ask("choose", combo="target", id="plugin:python/boom")
        app.command("build.run")

        def boom(st):
            return [p for p in st["code"]["problems"] if p["build"] and p["file"].replace("\\", "/").endswith("demo/cli.py")]

        s = app.wait("例外の場所が問題に出る", lambda st: boom(st) and not st["build"]["run"]["running"] and st, 60)
        c.ok("例外の行", boom(s)[0]["line"] == BOOM + 1, boom(s)[0])

    def debug():
        app.open(loop, LOOP, 0)
        app.key("Ctrl+F8")
        app.wait("ブレークポイントの印", lambda s: s["marks"]["Breakpoint"] == [LOOP], 15)
        app.command("debug.startFile")
        s = stopped(app, "止まる", timeout=90)
        c.ok("止まった行", s["marks"]["ExecLine"] == [LOOP], s["marks"])
        app.wait("変数 i = 1", lambda st: [v for v in st["debug"]["variables"] if v.startswith("i = 1")], 20)
        c.ok("変数 i が見える", True)
        app.shot("python-stopped")
        app.key("Ctrl+F8")
        app.command("debug.resume")
        s = app.wait("終わる", lambda st: not st["debug"]["active"] and st, 60)
        c.ok("出力に total 6", "total 6" in s["debug"]["output"], s["debug"]["output"][-300:])

    c.step("targets", targets)
    c.step("diagnostics", diagnostics)
    c.step("run_script", run_script)
    c.step("traceback_problem", traceback_problem)
    c.step("debug", debug)
    c.step("閉じる", lambda: app.close(10))

c.finish()
