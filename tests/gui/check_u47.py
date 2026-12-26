"""U47: 同梱プラグイン zig を、小さな Zig のプロジェクトで通す。
zls の構文エラー → zig build のエラーが問題に出る → zig build → zig build run → CodeLLDB で止まって変数が見える。
要るもの: tools/zls、tools/codelldb (scripts/fetch-tools.ps1) と、Zig 0.17 (tools/zig か PATH)。なければ飛ばす。
python tests/gui/check_u47.py --dir build
"""
import os
import shutil
import sys

from guilib import ROOT, App, Checker, line_of, setup

exe, work = setup("u47")
c = Checker()

tools = ROOT / "tools"
zig = tools / "zig/zig.exe" if (tools / "zig/zig.exe").exists() else shutil.which("zig")
if not zig or not (exe.parent / "zig-launch.exe").exists() or not all((tools / n).exists() for n in ("zls/zls.exe", "codelldb/extension")):
    print("飛ばす: zig、zig-launch.exe、tools/zls、tools/codelldb のどれかがない")
    sys.exit(0)

proj = work / "app"
(proj / "src").mkdir(parents=True)
(proj / "build.zig").write_text("""const std = @import("std");

pub fn build(b: *std.Build) void {
    const exe = b.addExecutable(.{
        .name = "demo",
        .root_module = b.createModule(.{
            .root_source_file = b.path("src/main.zig"),
            .target = b.standardTargetOptions(.{}),
            .optimize = b.standardOptimizeOption(.{}),
            .dwarf_format = .@"32",
        }),
    });
    b.installArtifact(exe);
    const run = b.addRunArtifact(exe);
    b.step("run", "Run the app").dependOn(&run.step);
}
""", "utf-8")
main = proj / "src/main.zig"
GOOD = """const std = @import("std");

fn add(a: i32, b: i32) i32 {
    return a + b;
}

pub fn main() void {
    var total: i32 = 0;
    var i: i32 = 1;
    while (i < 4) : (i += 1) {
        total = add(total, i);
    }
    std.debug.print("total {d}\\n", .{total});
}
"""
main.write_text(GOOD.replace("i32 = 0;", 'i32 = "x";'), "utf-8")
syntax = proj / "src/syntax.zig"
syntax.write_text("const a = ;\n", "utf-8")
STOP = line_of(GOOD, "total = add")

data = work / "data"
plugin = data / "plugins" / "zig"
shutil.copytree(ROOT / "plugins/zig", plugin, ignore=shutil.ignore_patterns("licenses", "*.cpp", "*.h"))
(plugin / "bin").mkdir()
for f in (exe.parent / "zig-launch.exe", exe.parent / "zig-targets.exe", tools / "zls/zls.exe"):
    shutil.copy2(f, plugin / "bin" / f.name)
# 同梱のときは PrestoIDE.exe の隣の tools。ここではリポジトリの tools を指す
manifest = plugin / "plugin.json"
manifest.write_text(manifest.read_text("utf-8").replace("{plugin}/../../tools", tools.as_posix()), "utf-8")
env = {"PATH": str(os.path.dirname(zig)) + ";" + os.environ["PATH"]}


def of(st, name, build):
    return [p for p in st["code"]["problems"] if p["build"] == build and p["file"].replace("\\", "/").endswith(name)]


def idle(st):
    return not st["build"]["run"]["running"]


with App(exe, data, proj, shots=work, extra_env=env) as app:
    def targets():
        s = app.wait("実行の対象が並ぶ", lambda st: "plugin:zig/zig build" in st.get("plugin", {}).get("targets", []) and st, 20)
        t = [x for x in s["plugin"]["targets"] if x.startswith("plugin:zig/")]
        c.ok("build / build run", t == ["plugin:zig/zig build", "plugin:zig/zig build run"], t)

    def diagnostics():
        app.open(syntax, 0, 0)
        s = app.wait("zls の構文エラー", lambda st: of(st, "src/syntax.zig", False) and st, 40)
        c.ok("1 行目のエラー", of(s, "src/syntax.zig", False)[0]["line"] == 1, of(s, "src/syntax.zig", False))
        app.shot("zig-diagnostics")

    def build_error():
        app.ask("choose", combo="target", id="plugin:zig/zig build")
        app.command("build.run")
        s = app.wait("ビルドのエラーが問題に出る", lambda st: of(st, "src/main.zig", True) and idle(st) and st, 60)
        c.ok("8 行目の型エラー", of(s, "src/main.zig", True)[0]["line"] == 8, of(s, "src/main.zig", True))
        main.write_text(GOOD, "utf-8")

    def run_script():
        app.ask("choose", combo="target", id="plugin:zig/zig build")
        app.command("build.run")
        app.wait("ビルドできる", lambda st: idle(st) and (proj / "zig-out/bin/demo.exe").exists() and st, 60)
        app.ask("choose", combo="target", id="plugin:zig/zig build run")
        app.command("build.run")
        s = app.wait("実行の出力", lambda st: "total 6" in st["build"]["run"]["text"] and idle(st) and st, 60)
        c.ok("実行できる", True, s["build"]["run"]["text"][-100:])

    def debug():
        app.open(main, STOP, 0)
        app.key("Ctrl+F8")
        app.wait("ブレークポイントの印", lambda s: s["marks"]["Breakpoint"] == [STOP], 15)
        app.command("debug.start")
        s = app.wait("止まる", lambda st: st["debug"]["active"] and not st["debug"]["running"] and st["debug"]["frames"] and st, 40)
        c.ok("止まった行", s["marks"]["ExecLine"] == [STOP], s["marks"])
        app.wait("変数 i = 1", lambda st: [v for v in st["debug"]["variables"] if v.startswith("i = 1")], 20)
        c.ok("変数 i が見える", True)
        app.shot("zig-stopped")
        app.key("Ctrl+F8")
        app.command("debug.resume")
        s = app.wait("終わる", lambda st: not st["debug"]["active"] and st, 30)
        c.ok("出力に total 6", "total 6" in s["debug"]["output"], s["debug"]["output"][-300:])

    c.step("targets", targets)
    c.step("diagnostics", diagnostics)
    c.step("build_error", build_error)
    c.step("run", run_script)
    c.step("debug", debug)
    c.step("閉じる", lambda: app.close(10))

c.finish()
