"""U46: 同梱プラグイン go を、小さな Go のモジュールで通す。
gopls の型エラーと補完 → go build のエラーが問題に出る → go run → dlv で止まって変数が見える → ファイルだけのデバッグ。
要るもの: tools/go、tools/gopls、tools/delve (scripts/fetch-tools.ps1)。なければ飛ばす。
python tests/gui/check_u46.py --dir build
"""
import shutil
import sys

from guilib import ROOT, App, Checker, line_of, setup

exe, work = setup("u46")
c = Checker()

tools = ROOT / "tools"
if not (exe.parent / "go-launch.exe").exists() or not all((tools / n).exists() for n in ("go/bin/go.exe", "gopls/gopls.exe", "delve/dlv.exe")):
    print("飛ばす: go-launch.exe か tools/go、tools/gopls、tools/delve がない")
    sys.exit(0)

proj = work / "app"
(proj / "cmd/hello").mkdir(parents=True)
(proj / "lib").mkdir()
(proj / "go.mod").write_text("module example.com/demo\n\ngo 1.27\n", "utf-8")
(proj / "lib/lib.go").write_text("package lib\n\nfunc Add(a, b int) int {\n\treturn a + b\n}\n", "utf-8")
hello = proj / "cmd/hello/main.go"
hello.write_text(
    'package main\n\nimport (\n\t"fmt"\n\n\t"example.com/demo/lib"\n)\n\nfunc main() {\n\ttotal := 0\n\tfor i := 1; i < 4; i++ {\n'
    '\t\ttotal = lib.Add(total, i)\n\t}\n\tfmt.Println("合計", total, suffix)\n}\n', "utf-8")
(proj / "cmd/hello/suffix.go").write_text('package main\n\nconst suffix = "です"\n', "utf-8")
STOP = line_of(hello.read_text("utf-8"), "total = lib.Add")
bad = proj / "lib/bad.go"
unopened = proj / "lib/unopened.go"  # 開いているファイルは言語サーバーの診断が優先されるので、ビルドのエラーは開かないファイルで見る

data = work / "data"
go = data / "plugins" / "go"
shutil.copytree(ROOT / "plugins/go", go, ignore=shutil.ignore_patterns("licenses", "*.cpp", "*.h"))
(go / "bin").mkdir()
for f in (exe.parent / "go-launch.exe", exe.parent / "go-targets.exe", tools / "gopls/gopls.exe", tools / "delve/dlv.exe"):
    shutil.copy2(f, go / "bin" / f.name)
# Go は PATH になくても、起動役が GOROOT から見つける。キャッシュは利用者のものを汚さない
env = {"GOROOT": str(tools / "go"), "GOCACHE": str(work / "gocache"), "GOPATH": str(work / "gopath"), "GOTELEMETRY": "off", "GOFLAGS": "-modcacherw"}


def of(st, name, build):
    return [p for p in st["code"]["problems"] if p["build"] == build and p["file"].replace("\\", "/").endswith(name)]


def debug_until_stop(app, command):
    app.open(hello, STOP, 0)
    app.key("Ctrl+F8")
    app.wait("ブレークポイントの印", lambda s: s["marks"]["Breakpoint"] == [STOP], 15)
    app.command(command)
    s = app.wait("止まる", lambda st: st["debug"]["active"] and not st["debug"]["running"] and st["debug"]["frames"] and st, 45)
    c.ok("止まった行", s["marks"]["ExecLine"] == [STOP], s["marks"])
    app.wait("変数 i = 1", lambda st: [v for v in st["debug"]["variables"] if v.startswith("i = 1")], 20)
    c.ok("変数 i が見える", True)


def debug_to_end(app):
    app.key("Ctrl+F8")
    app.command("debug.resume")
    s = app.wait("終わる", lambda st: not st["debug"]["active"] and st, 40)
    c.ok("出力に 合計 6 です", "合計 6 です" in s["debug"]["output"], s["debug"]["output"][-300:])
    left = [str(p) for d in (proj, go / "bin") for p in d.rglob("__debug_bin*")]
    c.ok("デバッグ用の exe を残さない", not left, left)


with App(exe, data, proj, shots=work, extra_env=env) as app:
    def targets():
        s = app.wait("実行の対象が並ぶ", lambda st: "plugin:go/go run ./cmd/hello" in st.get("plugin", {}).get("targets", []) and st, 30)
        t = [x for x in s["plugin"]["targets"] if x.startswith("plugin:go/")]
        c.ok("build / run / test / vet", t == [f"plugin:go/{n}" for n in ("go build", "go run ./cmd/hello", "go test", "go vet")], t)

    def diagnostics():
        bad.write_text('package lib\n\nvar Wrong int = "text"\n', "utf-8")
        app.open(bad, 2, 0)
        s = app.wait("gopls の型エラー", lambda st: of(st, "lib/bad.go", False) and st, 40)
        c.ok("3 行目の型エラー", of(s, "lib/bad.go", False)[0]["line"] == 3, of(s, "lib/bad.go", False))
        app.shot("go-diagnostics")
        bad.unlink()

    def build_error():
        unopened.write_text('package lib\n\nvar Wrong int = "text"\n', "utf-8")
        app.ask("choose", combo="target", id="plugin:go/go build")
        app.command("build.run")
        s = app.wait("ビルドのエラーが問題に出る", lambda st: of(st, "lib/unopened.go", True) and not st["build"]["run"]["running"] and st, 45)
        c.ok("行と桁", of(s, "lib/unopened.go", True)[0]["line"] == 3, of(s, "lib/unopened.go", True))
        unopened.unlink()

    def run_script():
        app.ask("choose", combo="target", id="plugin:go/go run ./cmd/hello")
        app.command("build.run")
        s = app.wait("実行の出力", lambda st: "合計 6 です" in st["build"]["run"]["text"] and st, 40)
        c.ok("実行できる", True, s["build"]["run"]["text"][-100:])
        app.wait("終わる", lambda st: not st["build"]["run"]["running"] and st, 20)

    def debug_target():
        debug_until_stop(app, "debug.start")
        app.shot("go-stopped")
        debug_to_end(app)

    def debug_file():
        debug_until_stop(app, "debug.startFile")
        debug_to_end(app)

    c.step("targets", targets)
    c.step("diagnostics", diagnostics)
    c.step("build_error", build_error)
    c.step("run", run_script)
    c.step("debug_target", debug_target)
    c.step("debug_file", debug_file)
    c.step("閉じる", lambda: app.close(10))

c.finish()
