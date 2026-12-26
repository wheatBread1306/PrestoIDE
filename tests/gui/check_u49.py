"""U49: 同梱プラグイン java を、ビルド ファイルのない小さなフォルダーで通す。
JDT.LS の型エラー → java Main.java のエラーが問題に出る → 実行 → 対象とファイルのデバッグ。JAVA_HOME は壊しておき、起動役が直すのを見る。
要るもの: tools/jdtls、tools/java-debug (scripts/fetch-tools.ps1) と JDK 21 以上。なければ飛ばす。
python tests/gui/check_u49.py --dir build
"""
import shutil
import subprocess
import sys

from guilib import ROOT, App, Checker, line_of, setup

exe, work = setup("u49")
c = Checker()

tools = ROOT / "tools"
launch = exe.parent / "java-launch.exe"
if not launch.exists() or not (tools / "jdtls/plugins").exists() or not (tools / "java-debug").exists() or subprocess.run([str(launch), "-version"], capture_output=True).returncode:
    print("飛ばす: java-launch.exe、tools/jdtls、tools/java-debug、JDK のどれかがない")
    sys.exit(0)

proj = work / "app"
(proj / "src/demo").mkdir(parents=True)
main = proj / "src/Main.java"
GOOD = """import demo.Calc;

public class Main {
    public static void main(String[] args) {
        int total = 0;
        for (int i = 1; i < 4; i++) {
            total = Calc.add(total, i);
        }
        System.out.println("合計 " + total);
    }
}
"""
main.write_text(GOOD, "utf-8")
(proj / "src/demo/Calc.java").write_text("package demo;\n\npublic class Calc {\n    public static int add(int a, int b) {\n        return a + b;\n    }\n}\n", "utf-8")
bad = proj / "src/demo/Bad.java"
STOP = line_of(GOOD, "total = Calc.add")

data = work / "data"
plugin = data / "plugins/java"
(plugin / "bin").mkdir(parents=True)
(plugin / "java-debug").mkdir()
shutil.copy2(ROOT / "plugins/java/plugin.json", plugin)
for n in ("java-launch.exe", "java-targets.exe", "java-bridge.exe"):
    shutil.copy2(exe.parent / n, plugin / "bin")
shutil.copytree(tools / "jdtls/plugins", plugin / "jdtls/plugins")
shutil.copytree(tools / "jdtls/config_win", plugin / "jdtls/config_win")
shutil.copy2(tools / "java-debug/com.microsoft.java.debug.plugin.jar", plugin / "java-debug")


def of(st, name, build):
    return [p for p in st["code"]["problems"] if p["build"] == build and p["file"].replace("\\", "/").endswith(name)]


def debug(app, command):
    app.open(main, STOP, 0)
    app.key("Ctrl+F8")
    app.wait("ブレークポイントの印", lambda s: s["marks"]["Breakpoint"] == [STOP], 15)
    app.command(command)
    s = app.wait("止まる", lambda st: st["debug"]["active"] and not st["debug"]["running"] and st["debug"]["frames"] and st, 40)
    c.ok("止まった行", s["marks"]["ExecLine"] == [STOP], s["marks"])
    app.wait("変数 i = 1", lambda st: [v for v in st["debug"]["variables"] if v.startswith("i = 1")], 20)
    c.ok("変数 i が見える", True)
    app.shot("java-stopped")
    app.key("Ctrl+F8")
    app.command("debug.resume")
    s = app.wait("終わる", lambda st: not st["debug"]["active"] and st, 30)
    c.ok("出力に 合計 6", "合計 6" in s["debug"]["output"], s["debug"]["output"][-300:])


with App(exe, data, proj, shots=work, extra_env={"JAVA_HOME": r"C:\no\such\jdk"}) as app:
    def targets():
        s = app.wait("実行の対象が並ぶ", lambda st: "plugin:java/java src/Main.java" in st.get("plugin", {}).get("targets", []) and st, 20)
        c.ok("java src/Main.java", True, s["plugin"]["targets"])

    def diagnostics():
        bad.write_text('package demo;\n\nclass Bad {\n    int x = "text";\n}\n', "utf-8")
        app.open(bad, 0, 0)
        s = app.wait("JDT.LS の型エラー", lambda st: of(st, "demo/Bad.java", False) and st, 60)
        c.ok("4 行目の型エラーだけ", [p["line"] for p in of(s, "demo/Bad.java", False)] == [4], of(s, "demo/Bad.java", False))
        app.shot("java-diagnostics")

    def debug_refused():
        # ほかのファイルのエラーでは止めない (java-debug の動き)。動かすファイルのエラーなら、理由を出して始めない
        main.write_text(GOOD.replace("int total = 0", 'int total = "x"'), "utf-8")
        app.open(main, 0, 0)
        app.wait("Main.java の型エラー", lambda st: of(st, "src/Main.java", False), 30)
        app.command("debug.startFile")
        app.wait("始まらずに終わる", lambda st: not st["debug"]["active"] and "コンパイル エラーがある" in st["debug"]["output"], 40)
        c.ok("コンパイル エラーがあると言う", True)
        main.write_text(GOOD, "utf-8")
        app.wait("直すと消える", lambda st: not of(st, "src/Main.java", False), 30)

    def outside_change():
        app.open(main, 0, 0)
        bad.write_text("package demo;\n\nclass Bad {\n    int x = 1;\n}\n", "utf-8")
        app.wait("開いていないファイルの修正が伝わる", lambda st: not of(st, "demo/Bad.java", False), 30)
        c.ok("外での変更が JDT.LS に伝わる", True)

    def run_error():
        main.write_text(GOOD.replace("int total = 0", 'int total = "x"'), "utf-8")
        app.ask("choose", combo="target", id="plugin:java/java src/Main.java")
        app.command("build.run")
        s = app.wait("終わる", lambda st: "終了コード 1" in st["build"]["run"]["text"] and st, 40)
        c.ok("javac の行が出力にある", "Main.java:5:" in s["build"]["run"]["text"], s["build"]["run"]["text"][-300:])
        main.write_text(GOOD, "utf-8")

    def run_script():
        app.command("build.run")
        s = app.wait("実行の出力", lambda st: "合計 6" in st["build"]["run"]["text"] and not st["build"]["run"]["running"] and st, 40)
        c.ok("実行できる", True, s["build"]["run"]["text"][-60:])

    c.step("targets", targets)
    c.step("diagnostics", diagnostics)
    c.step("debug_refused", debug_refused)
    c.step("outside_change", outside_change)
    c.step("run_error", run_error)
    c.step("run", run_script)
    c.step("debug_target", lambda: debug(app, "debug.start"))
    c.step("debug_file", lambda: debug(app, "debug.startFile"))
    c.step("フォルダーを汚さない", lambda: c.ok("src だけ", [p.name for p in proj.iterdir()] == ["src"], [p.name for p in proj.iterdir()]))
    c.step("閉じる", lambda: app.close(15))

c.finish()
