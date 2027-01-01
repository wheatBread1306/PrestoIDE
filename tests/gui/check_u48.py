"""U48: 同梱プラグイン hlsl。DXC の誤りが開いたとき・打ったとき・取り込むファイルの保存で変わる、dxc_flags.txt、
.hlsli と Unreal の .usf は色分けだけ、dxc.exe がないときの知らせ。
要るもの: tools/dxc (scripts/fetch-tools.ps1)。なければ飛ばす。  python tests/gui/check_u48.py --dir build
"""
import shutil
import sys

from guilib import ROOT, App, Checker, setup

exe, work = setup("u48")
c = Checker()
dxc = ROOT / "tools/dxc/bin/x64"
if not (exe.parent / "hlsl-check.exe").exists() or not (dxc / "dxc.exe").exists():
    print("飛ばす: hlsl-check.exe か tools/dxc がない")
    sys.exit(0)

proj = work / "シェーダー"
(proj / "inc").mkdir(parents=True)
(proj / "CMakeLists.txt").write_text("cmake_minimum_required(VERSION 3.20)\nproject(x NONE)\n", "utf-8")
common = proj / "inc/common.hlsli"
common.write_text("float4 tint() { return 1; }\n", "utf-8")
ok = proj / "ok.hlsl"
ok.write_text('#include "inc/common.hlsli"\nTexture2D t; SamplerState s;\nfloat4 ps(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target\n{\n'
              '    return t.Sample(s, uv) * tint(); // 日本語\n}\n[numthreads(8, 8, 1)]\nvoid cs(uint3 id : SV_DispatchThreadID) {}\n', "utf-8")
bad = proj / "bad.hlsl"
bad.write_text("float4 ps() : SV_Target\n{\n    return missing;\n}\n", "utf-8")
flag = proj / "flag.hlsl"
flag.write_text("float4 ps() : SV_Target { return FROM_FLAGS; }\n", "utf-8")
(proj / "dxc_flags.txt").write_text("# test\n-DFROM_FLAGS=1\n", "utf-8")
usf = proj / "ue.usf"
usf.write_text('#include "/Engine/Private/Common.ush"\nfloat4 Main() : SV_Target0 { return View.Nothing; }\n', "utf-8")

data = work / "data"
plugin = data / "plugins/hlsl"
(plugin / "bin").mkdir(parents=True)
shutil.copy2(ROOT / "plugins/hlsl/plugin.json", plugin)
for f in (exe.parent / "hlsl-check.exe", dxc / "dxc.exe", dxc / "dxcompiler.dll"):
    shutil.copy2(f, plugin / "bin" / f.name)


def of(st, path):
    return [p for p in st["code"]["problems"] if p["file"].replace("\\", "/").endswith("/" + path.name)]


with App(exe, data, proj, shots=work) as app:
    def errors():
        app.open(bad, 0, 0)
        s = app.wait("DXC の誤り", lambda st: of(st, bad) and st, 30)
        c.ok("3 行目 12 桁", (of(s, bad)[0]["line"], of(s, bad)[0]["col"]) == (3, 12), of(s, bad))
        app.shot("hlsl-error")

    def clean():
        for f in (ok, flag, usf, common):
            app.open(f, 0, 0)
        # bad の誤りが出たあとに開いた分も、検査が終わるのを待つ: ok を壊して直す
        app.open(ok, 0, 0)
        app.type("x")
        app.wait("打つと誤りが出る", lambda st: of(st, ok), 20)
        app.command("edit.undo")
        s = app.wait("戻すと消える", lambda st: not of(st, ok) and st, 20)
        for f in (ok, flag, usf, common):
            c.ok(f"{f.name} に誤りがない", not of(s, f), of(s, f))
        app.shot("hlsl-ok")

    def include():
        common.write_text("float4 tint() { return nothing; }\n", "utf-8")
        app.open(bad, 0, 0)
        app.type(" ")
        app.key("Ctrl+S")  # 保存すると、開いているものを全部調べ直す
        s = app.wait("取り込んだファイルの誤り", lambda st: of(st, ok) and st, 20)
        c.ok("#include の行に出る", of(s, ok)[0]["line"] == 1 and "common.hlsli:1" in of(s, ok)[0]["message"], of(s, ok))

    def network():
        net = proj / "net.hlsl"
        # .invalid は決してつながらない名前。開かずに断るので、取り込みの行に専用の文が出る
        net.write_text('#define P "//nowhere.invalid/s/a.hlsli"\n#include P\n', "utf-8")
        app.open(net, 0, 0)
        s = app.wait("ネットワークの取り込みを断る", lambda st: of(st, net) and st, 30)
        c.ok("#include の行に断りが出る", of(s, net)[0]["line"] == 2 and "取り込めません" in of(s, net)[0]["message"], of(s, net))

    c.step("errors", errors)
    c.step("clean", clean)
    c.step("include", include)
    c.step("network", network)
    c.step("閉じる", lambda: app.kill())

(plugin / "bin/dxc.exe").unlink()
with App(exe, data, proj, shots=work) as app:
    def missing():
        app.open(bad, 0, 0)
        s = app.wait("知らせが出る", lambda st: of(st, bad) and st, 30)
        c.ok("dxc.exe がないと言う", "dxc.exe" in of(s, bad)[0]["message"], of(s, bad))

    c.step("missing", missing)

c.finish()
