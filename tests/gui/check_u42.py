"""U42: GLSL (同梱プラグイン glsl)。.frag の言語認識、glslang の診断、
シェーダーのプレビュー (WebGL2 のタブ: コンパイル成功、エラーの行番号、時間が進む、一時停止、Shadertoy 形式、編集の反映)。
要るもの: tools/glslang (scripts/fetch-tools.ps1)。なければ飛ばす。
ビルド先で試すときは、plugins/glsl と tools の exe を data_dir/plugins/glsl に置いて動かす。
python tests/gui/check_u42.py --dir build
"""
import json
import shutil
import sys
import time
from pathlib import Path

from guilib import ROOT, App, Checker, line_of, setup

exe, work = setup("u42")
c = Checker()

glslang = ROOT / "tools/glslang/bin/glslang.exe"
if not glslang.exists():
    print("飛ばす: tools/glslang がない (scripts/fetch-tools.ps1)")
    sys.exit(0)

proj = work / "shaders"
proj.mkdir()
(proj / ".git").mkdir()  # 上にあるリポジトリの根が選ばれないように

OK_FRAG = """#version 300 es
precision highp float;
uniform vec3 iResolution;
uniform float iTime;
out vec4 fragColor;
void main() {
    fragColor = vec4(1.0, 0.0, 0.0, 1.0);
    // PLACEHOLDER
}
"""
ok = proj / "ok.frag"
ok.write_text(OK_FRAG, "utf-8", newline="\n")

bad = proj / "bad.frag"
bad.write_text("""#version 300 es
precision highp float;
out vec4 fragColor;
void main() {
    fragColor = vec4(1.0) + undefinedThing;
}
""", "utf-8", newline="\n")
BAD_LINE = line_of(bad.read_text("utf-8"), "undefinedThing") + 1  # 1 始まり

toy = proj / "toy.frag"
toy.write_text("""// Shadertoy 形式
void mainImage(out vec4 fragColor, in vec2 fragCoord) {
    vec2 uv = fragCoord / iResolution.xy;
    fragColor = vec4(0.0, 0.0, 1.0, 1.0);
}
""", "utf-8", newline="\n")

toybad = proj / "toybad.frag"
toybad.write_text("""// Shadertoy 形式の誤り
void mainImage(out vec4 fragColor, in vec2 fragCoord) {
    fragColor = vec4(0.0, 1.0, 0.0, 1.0) * missing;
}
""", "utf-8", newline="\n")
TOYBAD_LINE = line_of(toybad.read_text("utf-8"), "missing") + 1

anim = proj / "anim.frag"
anim.write_text("""#version 300 es
precision highp float;
uniform float iTime;
uniform vec3 iResolution;
out vec4 fragColor;
void main() {
    fragColor = vec4(fract(iTime), 0.0, 0.0, 1.0);
}
""", "utf-8", newline="\n")

desktop = proj / "desktop.frag"
desktop.write_text("""#version 450
layout(location = 0) out vec4 fragColor;
void main() {
    fragColor = vec4(1.0);
}
""", "utf-8", newline="\n")

util = proj / "util.glsl"
util.write_text("float twice(float x) {\n    return x * 2.0;\n}\n", "utf-8", newline="\n")
vert = proj / "quad.vert"
vert.write_text("""#version 450
layout(location = 0) in vec2 pos;
void main() {
    gl_Position = vec4(pos, 0.0, 1.0) + oops;
}
""", "utf-8", newline="\n")
VERT_LINE = line_of(vert.read_text("utf-8"), "oops") + 1

data = work / "data"
glsl = data / "plugins" / "glsl"
shutil.copytree(ROOT / "plugins/glsl", glsl, ignore=shutil.ignore_patterns("licenses"))
for f in (ROOT / "sdk/preview").glob("shader_player.*"):
    shutil.copy2(f, glsl / "preview")
(glsl / "bin").mkdir()
shutil.copy2(glslang, glsl / "bin/glslang.exe")
shutil.copy2(exe.parent / "glsl-check.exe", glsl / "bin/glsl-check.exe")


def same(a, b):
    return a is not None and a != "" and Path(a) == Path(b)


def wait_until(cond, timeout=10, interval=0.05):
    end = time.time() + timeout
    while time.time() < end:
        if cond():
            return True
        time.sleep(interval)
    return cond()


def run_js(app, code, path=None, timeout=10):
    args = dict(action="script", code=code)
    if path:
        args["path"] = str(path)
    seq = app.ask("preview", **args)["seq"]
    s = app.wait("シェーダーのスクリプト完了", lambda st: st["preview"]["scriptSeq"] >= seq and st, timeout)
    return s["preview"]["scriptOk"], s["preview"]["scriptResult"]


def page_state(app, path=None):
    ok_, res = run_js(app, "window.PrestoShader ? PrestoShader.state() : '{}'", path)
    return json.loads(json.loads(res)) if ok_ and res else {}


def pixel(app, x, y, path=None):
    ok_, res = run_js(app, f"PrestoShader.pixel({x},{y})", path)
    return json.loads(json.loads(res)) if ok_ and res else None


def tab_for(s, path):
    return next((t for t in s["preview"]["tabs"] if same(t["path"], path)), None)


def problems_of(s, name):
    return [p for p in s["code"]["problems"] if not p["build"] and p["file"].replace("\\", "/").endswith(name)]


def open_preview(app, path, expect_ok=True):
    app.open(path, 0, 0)
    app.wait("エディターで前面", lambda st: same(st.get("active"), path) and st, 10)
    app.command("preview.open")
    app.wait("プレビューのタブ", lambda st: tab_for(st, path) and tab_for(st, path)["visible"] and st, 10)
    app.wait("ページの準備", lambda st: (tab_for(st, path)["ready"] or tab_for(st, path)["failed"]) and st, 25)
    wait_until(lambda: page_state(app, path).get("compiles", 0) >= 1, 15)
    if expect_ok:
        wait_until(lambda: page_state(app, path).get("ok"), 15)


def near(px, want, tol=3):
    return px is not None and all(abs(a - b) <= tol for a, b in zip(px, want))


with App(exe, data, proj, shots=work) as app:
    app.wait("フォルダーが開く", lambda st: st.get("root") and st, 10)

    def language():
        for name in ("ok.frag", "quad.vert", "util.glsl"):
            app.open(proj / name, 0, 0)
            s = app.wait(f"{name} が前面", lambda st: same(st.get("active"), proj / name) and st, 10)
            c.ok(f"{name} の言語 ID は glsl", s.get("languageId") == "glsl", s.get("languageId"))
        app.shot("u42_glsl_highlight")

    def server():
        app.open(ok, 0, 0)
        s = app.wait("glsl の言語サーバー", lambda st: same(st.get("active"), ok) and st["code"]["running"] and st, 15)
        c.ok("言語サーバーが起動する", s["code"]["running"], s["code"]["running"])

    def diagnostics():
        app.open(bad, 0, 0)
        s = app.wait("glslang の診断", lambda st: [p for p in problems_of(st, "bad.frag") if "undeclared" in p["message"]] and st, 30)
        p = [p for p in problems_of(s, "bad.frag") if "undeclared" in p["message"]][0]
        c.ok("エラーの行", p["line"] == BAD_LINE, p)
        app.shot("u42_diagnostics")
        app.open(vert, 0, 0)
        s = app.wait(".vert も検査される", lambda st: [p for p in problems_of(st, "quad.vert") if "oops" in p["message"]] and st, 30)
        c.ok(".vert のエラーの行", [p for p in problems_of(s, "quad.vert") if "oops" in p["message"]][0]["line"] == VERT_LINE)
        app.open(ok, 0, 0)
        time.sleep(1.5)
        s = app.state()
        c.ok("正しいシェーダーにはエラーが出ない", not [p for p in problems_of(s, "ok.frag") if p["severity"] == 1], problems_of(s, "ok.frag"))
        c.ok("main の無い .glsl は検査しない", not problems_of(s, "util.glsl"), problems_of(s, "util.glsl"))
        app.open(desktop, 0, 0)
        time.sleep(1.5)
        s = app.state()
        c.ok("デスクトップ GLSL (#version 450) は glslang を通る", not [p for p in problems_of(s, "desktop.frag") if p["severity"] == 1],
             problems_of(s, "desktop.frag"))
        app.open(toybad, 0, 0)
        s = app.wait("Shadertoy 形式の誤りも行が合う", lambda st: [p for p in problems_of(st, "toybad.frag") if "missing" in p["message"]] and st, 30)
        c.ok("mainImage の補った分を行番号に含めない", [p for p in problems_of(s, "toybad.frag") if "missing" in p["message"]][0]["line"] == TOYBAD_LINE,
             problems_of(s, "toybad.frag"))

    def network():
        net = proj / "net.frag"
        # .invalid は決してつながらない名前。glslang に渡す前に断る
        net.write_text('#version 450\n#extension GL_GOOGLE_include_directive : enable\n#include "//nowhere.invalid/s/a.h"\nvoid main() {}\n', "utf-8")
        app.open(net, 0, 0)
        s = app.wait("ネットワークの取り込みを断る", lambda st: problems_of(st, "net.frag") and st, 30)
        p = problems_of(s, "net.frag")
        c.ok("#include の行に断りが出る", p[0]["line"] == 3 and "取り込めません" in p[0]["message"], p)

    def preview_ok():
        open_preview(app, ok)
        ps = page_state(app, ok)
        c.ok("WebGL2 が使える", not ps.get("failed"), ps)
        print(f"  WebGL2: {ps.get('glVersion')} / {ps.get('renderer')}")
        c.ok("コンパイルできた", ps.get("ok") and ps.get("hasProgram") and not ps.get("errors"), ps)
        c.ok("void main の形", ps.get("mode") == "main" and ps.get("esVersion") == 300, ps)
        got = wait_until(lambda: near(pixel(app, 4, 4, ok), (255, 0, 0, 255)), 10)
        c.ok("赤く塗られる", got, pixel(app, 4, 4, ok))
        c.ok("状態の行に fps が出る", "fps" in json.loads(run_js(app, "document.getElementById('status').textContent", ok)[1]))
        t0 = page_state(app, ok)
        time.sleep(1.0)
        t1 = page_state(app, ok)
        c.ok("時間が進む", t1["time"] > t0["time"] + 0.5 and t1["frame"] > t0["frame"], (t0["time"], t1["time"]))
        c.ok("fps が出る", t1["fps"] > 1, t1["fps"])
        c.ok("解像度が入る", t1["width"] > 100 and t1["height"] > 100, (t1["width"], t1["height"]))
        ok_, txt = run_js(app, "document.getElementById('notice').textContent", ok)
        c.ok("WebGL2 と GLSL ES の違いを書いている", "WebGL2" in txt and "450" in txt, txt)
        app.shot("u42_preview")

    def controls():
        run_js(app, "document.getElementById('bPlay').click()", ok)
        a = page_state(app, ok)
        time.sleep(0.6)
        b = page_state(app, ok)
        c.ok("一時停止で時間が止まる", a["paused"] and abs(b["time"] - a["time"]) < 0.01, (a["time"], b["time"]))
        run_js(app, "document.getElementById('bPlay').click()", ok)
        time.sleep(0.5)
        d = page_state(app, ok)
        c.ok("再生で動き出す", not d["paused"] and d["time"] > b["time"] + 0.2, (b["time"], d["time"]))
        run_js(app, "PrestoShader.pause();PrestoShader.resetTime()", ok)
        time.sleep(0.3)
        e = page_state(app, ok)
        c.ok("時間を戻せる", e["time"] < 0.01 and e["frame"] <= 1, e)
        run_js(app, "PrestoShader.play()", ok)

    def preview_anim():
        open_preview(app, anim)
        run_js(app, "PrestoShader.pause();PrestoShader.resetTime()", anim)
        time.sleep(0.4)
        p0 = pixel(app, 4, 4, anim)
        run_js(app, "document.getElementById('bReset').click()", anim)
        c.ok("iTime が色に届く (時間 0 は黒)", p0 is not None and p0[0] <= 3, p0)
        run_js(app, "PrestoShader.play()", anim)
        got = wait_until(lambda: (pixel(app, 4, 4, anim) or [0])[0] > 10, 5)
        c.ok("時間が進むと赤が増える", got, pixel(app, 4, 4, anim))

    def preview_error():
        open_preview(app, bad, expect_ok=False)
        wait_until(lambda: page_state(app, bad).get("errors"), 10)
        ps = page_state(app, bad)
        c.ok("コンパイルできない", ps.get("ok") is False and ps.get("errorsShown"), ps)
        errs = ps.get("errors") or []
        c.ok("エラーの行がエディターの行と同じ", errs and errs[0]["line"] == BAD_LINE and "undefinedThing" in errs[0]["text"], errs)
        ok_, txt = run_js(app, "document.getElementById('errList').textContent", bad)
        c.ok("エラーの一覧に行と内容が出る", str(BAD_LINE) in txt and "undefinedThing" in txt, txt)
        app.shot("u42_preview_error")

    def preview_toy():
        open_preview(app, toy)
        ps = page_state(app, toy)
        c.ok("mainImage 形式が動く", ps.get("ok") and ps.get("mode") == "mainImage", ps)
        got = wait_until(lambda: near(pixel(app, 4, 4, toy), (0, 0, 255, 255)), 10)
        c.ok("青く塗られる", got, pixel(app, 4, 4, toy))
        open_preview(app, toybad, expect_ok=False)
        wait_until(lambda: page_state(app, toybad).get("errors"), 10)
        ps = page_state(app, toybad)
        errs = ps.get("errors") or []
        c.ok("mainImage のエラーも利用者の行番号", errs and errs[0]["line"] == TOYBAD_LINE, errs)

    def preview_desktop():
        open_preview(app, desktop, expect_ok=False)
        wait_until(lambda: page_state(app, desktop).get("errors"), 10)
        ps = page_state(app, desktop)
        c.ok("#version 450 は WebGL2 では通らず、案内が出る", ps.get("ok") is False and ps.get("esVersion") == 0, ps)
        ok_, hint = run_js(app, "document.getElementById('errHint').textContent", desktop)
        c.ok("直し方の案内", "300 es" in hint, hint)

    def live_edit():
        # 保存せずに編集した内容がプレビューに届く (未保存の文書のまま)
        app.open(ok, line_of(OK_FRAG, "PLACEHOLDER"), 4)
        app.wait("エディターで前面", lambda st: same(st.get("active"), ok) and st, 10)
        app.type("fragColor = vec4(0.0, 1.0, 0.0, 1.0);")
        time.sleep(0.5)
        c.ok("文書は未保存のまま", "vec4(0.0, 1.0, 0.0, 1.0)" in app.text() and "vec4(0.0, 1.0, 0.0" not in ok.read_text("utf-8"))
        before = tab_for(app.state(), ok)["pushes"]
        app.command("preview.open")
        app.wait("プレビューが前面", lambda st: tab_for(st, ok)["visible"] and st, 10)
        app.wait("ソースが届く", lambda st: tab_for(st, ok)["pushes"] > before and st, 10)
        got = wait_until(lambda: near(pixel(app, 4, 4, ok), (0, 255, 0, 255)), 10)
        c.ok("編集が反映されて緑になる", got, pixel(app, 4, 4, ok))
        # 編集が壊れると、直前の絵のままエラーを出す
        app.open(ok, line_of(OK_FRAG, "PLACEHOLDER"), 4)
        app.type(" nonsense")
        time.sleep(0.3)
        app.command("preview.open")
        app.wait("プレビューが前面", lambda st: tab_for(st, ok)["visible"] and st, 10)
        wait_until(lambda: page_state(app, ok).get("errors"), 10)
        ps = page_state(app, ok)
        c.ok("壊れた編集はエラーになる", ps.get("ok") is False and ps.get("errors"), ps)
        c.ok("直前に動いていた絵は残る", ps.get("hasProgram") and near(pixel(app, 4, 4, ok), (0, 255, 0, 255)), pixel(app, 4, 4, ok))

    def save_check():
        # 壊れた編集のまま保存すると、保存の後の検査が glslang のエラーを出す (行は 8: PLACEHOLDER の行)
        app.open(ok, 0, 0)
        app.wait("エディターで前面", lambda st: same(st.get("active"), ok) and st, 10)
        app.key("Ctrl+S")
        s = app.wait("保存後の検査", lambda st: [p for p in problems_of(st, "ok.frag") if p["severity"] == 1] and st, 30)
        errs = [p for p in problems_of(s, "ok.frag") if p["severity"] == 1]
        c.ok("保存したファイルのエラーが問題に出る", errs and errs[0]["line"] == line_of(OK_FRAG, "PLACEHOLDER") + 1, errs)
        c.ok("ディスクにも書かれた", "nonsense" in ok.read_text("utf-8"))
        app.shot("u42_after_save")

    def close_tab():
        app.ask("preview", action="close", path=str(ok))
        s = app.wait("タブが閉じる", lambda st: not tab_for(st, ok) and st, 10)
        c.ok("プレビューのタブを閉じられる", not tab_for(s, ok))

    c.step("language", language)
    c.step("server", server)
    c.step("diagnostics", diagnostics)
    c.step("network", network)
    c.step("preview_ok", preview_ok)
    c.step("controls", controls)
    c.step("preview_anim", preview_anim)
    c.step("preview_error", preview_error)
    c.step("preview_toy", preview_toy)
    c.step("preview_desktop", preview_desktop)
    c.step("live_edit", live_edit)
    c.step("save_check", save_check)
    c.step("close_tab", close_tab)
    c.step("閉じる", lambda: app.close(10))

c.finish()
