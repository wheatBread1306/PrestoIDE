"""U43: WGSL (同梱プラグイン wgsl)。.wgsl の言語認識、言語サーバー (wgsl-analyzer) の診断 (構文・型・naga の検査)、
シェーダーのプレビュー (WebGPU のタブ: コンパイル成功、エラーの行番号、時間が進む、一時停止、自前の @vertex、@compute は動かせない、編集の反映)。
要るもの: tools/wgsl-analyzer (scripts/fetch-tools.ps1)。なければ飛ばす。WebGPU が使えない環境では、WebGPU に頼る確認だけを飛ばして、そう表示する。
ビルド先で試すときは、plugins/wgsl と tools の exe を data_dir/plugins/wgsl に置いて動かす。
python tests/gui/check_u43.py --dir build
"""
import json
import shutil
import sys
import time
from pathlib import Path

from guilib import ROOT, App, Checker, line_of, setup

exe, work = setup("u43")
c = Checker()

analyzer = ROOT / "tools/wgsl-analyzer/wgsl-analyzer.exe"
if not analyzer.exists():
    print("飛ばす: tools/wgsl-analyzer がない (scripts/fetch-tools.ps1)")
    sys.exit(0)

proj = work / "shaders"
proj.mkdir()
(proj / ".git").mkdir()  # 上にあるリポジトリの根が選ばれないように

UNIFORMS = """struct Uniforms {
    iResolution: vec3f,
    iTime: f32,
    iMouse: vec4f,
    iTimeDelta: f32,
    iFrame: u32,
}
@group(0) @binding(0) var<uniform> u: Uniforms;
"""

OK_WGSL = UNIFORMS + """// 赤で塗る
@fragment
fn fs_main(@builtin(position) pos: vec4f) -> @location(0) vec4f {
    let res = u.iResolution;
    return vec4f(1.0, 0.0, 0.0, 1.0);
    // PLACEHOLDER
}
"""
ok = proj / "ok.wgsl"
ok.write_text(OK_WGSL, "utf-8", newline="\n")

bad = proj / "bad.wgsl"  # 型の誤り (wgsl-analyzer と naga が見つける)
bad.write_text("""@fragment
fn fs_main(@builtin(position) pos: vec4f) -> @location(0) vec4f {
    let a: f32 = 1.0;
    let b: i32 = a;
    return vec4f(1.0, 0.0, 0.0, 1.0);
}
""", "utf-8", newline="\n")
BAD_LINE = line_of(bad.read_text("utf-8"), "let b: i32") + 1  # 1 始まり

undef = proj / "undef.wgsl"
undef.write_text("""@fragment
fn fs_main(@builtin(position) pos: vec4f) -> @location(0) vec4f {
    return vec4f(missing_name, 0.0, 0.0, 1.0);
}
""", "utf-8", newline="\n")
UNDEF_LINE = line_of(undef.read_text("utf-8"), "missing_name") + 1

syntax = proj / "syntax.wgsl"
syntax.write_text("""@fragment
fn fs_main(@builtin(position) pos: vec4f) -> @location(0) vec4f {
    var c: f32 = ;
    return vec4f(c, 0.0, 0.0, 1.0);
}
""", "utf-8", newline="\n")
SYNTAX_LINE = line_of(syntax.read_text("utf-8"), "var c") + 1

anim = proj / "anim.wgsl"
anim.write_text(UNIFORMS + """@fragment
fn fs_main(@builtin(position) pos: vec4f) -> @location(0) vec4f {
    return vec4f(fract(u.iTime), 0.0, 0.0, 1.0);
}
""", "utf-8", newline="\n")

implicit = proj / "implicit.wgsl"  # ユニフォームを宣言しない。プレビューが presto: PrestoUniforms を補う (エディターの診断では未定義に見える)
implicit.write_text("""@fragment
fn fs_main(@builtin(position) pos: vec4f) -> @location(0) vec4f {
    return vec4f(0.0, 1.0, 0.0, f32(presto.iFrame) * 0.0 + 1.0);
}
""", "utf-8", newline="\n")

mouse = proj / "mouse.wgsl"  # iMouse を色にする。原点は左上 (@builtin(position) と同じ)
mouse.write_text(UNIFORMS + """@fragment
fn fs_main(@builtin(position) pos: vec4f) -> @location(0) vec4f {
    return vec4f(u.iMouse.x / u.iResolution.x, u.iMouse.y / u.iResolution.y, 0.0, 1.0);
}
""", "utf-8", newline="\n")

own = proj / "own.wgsl"  # 自前の @vertex を使う。全画面の三角形を、位置と UV として自分で出す
own.write_text("""struct VsOut {
    @builtin(position) position: vec4f,
    @location(0) uv: vec2f,
}

@vertex
fn vs_main(@builtin(vertex_index) i: u32) -> VsOut {
    var p = array<vec2f, 3>(vec2f(-1.0, -1.0), vec2f(3.0, -1.0), vec2f(-1.0, 3.0));
    var out: VsOut;
    out.position = vec4f(p[i], 0.0, 1.0);
    out.uv = p[i];
    return out;
}

@fragment
fn fs_main(in: VsOut) -> @location(0) vec4f {
    return vec4f(0.0, 0.0, 1.0, 1.0);
}
""", "utf-8", newline="\n")

compute = proj / "compute.wgsl"
compute.write_text("""@group(0) @binding(0) var<storage, read_write> data: array<f32>;

@compute @workgroup_size(64)
fn main(@builtin(global_invocation_id) id: vec3u) {
    data[id.x] = data[id.x] * 2.0;
}
""", "utf-8", newline="\n")

nofrag = proj / "nofrag.wgsl"
nofrag.write_text("fn helper(x: f32) -> f32 {\n    return x * 2.0;\n}\n", "utf-8", newline="\n")

data = work / "data"
wgsl = data / "plugins" / "wgsl"
shutil.copytree(ROOT / "plugins/wgsl", wgsl, ignore=shutil.ignore_patterns("licenses"))
for f in (ROOT / "sdk/preview").glob("shader_player.*"):
    shutil.copy2(f, wgsl / "preview")
(wgsl / "bin").mkdir()
shutil.copy2(analyzer, wgsl / "bin/wgsl-analyzer.exe")

gpu = {"available": None}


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
    wait_until(lambda: page_state(app, path).get("failed") or page_state(app, path).get("compiles", 0) >= 1, 20)
    if expect_ok and gpu["available"]:
        wait_until(lambda: page_state(app, path).get("ok"), 15)


def near(px, want, tol=3):
    return px is not None and all(abs(a - b) <= tol for a, b in zip(px, want))


def need_gpu(name):
    if not gpu["available"]:
        print(f"  飛ばす (WebGPU が使えない): {name}")
        return False
    return True


with App(exe, data, proj, shots=work) as app:
    app.wait("フォルダーが開く", lambda st: st.get("root") and st, 10)

    def language():
        for name in ("ok.wgsl", "compute.wgsl"):
            app.open(proj / name, 0, 0)
            s = app.wait(f"{name} が前面", lambda st: same(st.get("active"), proj / name) and st, 10)
            c.ok(f"{name} の言語 ID は wgsl", s.get("languageId") == "wgsl", s.get("languageId"))
        app.shot("u43_wgsl_highlight")

    def server():
        app.open(ok, 0, 0)
        s = app.wait("wgsl-analyzer が動く", lambda st: st["code"]["running"] and st, 30)
        c.ok("言語サーバーが起動した", s["code"]["running"])
        time.sleep(1.5)
        s = app.state()
        c.ok("正しいシェーダーにはエラーが出ない", not [p for p in problems_of(s, "ok.wgsl") if p["severity"] == 1], problems_of(s, "ok.wgsl"))

    def diagnostics():
        app.open(bad, 0, 0)
        s = app.wait("型の誤りの診断", lambda st: [p for p in problems_of(st, "bad.wgsl") if p["severity"] == 1] and st, 30)
        errs = [p for p in problems_of(s, "bad.wgsl") if p["severity"] == 1]
        c.ok("型の誤りの行", any(p["line"] == BAD_LINE for p in errs), errs)
        app.shot("u43_diagnostics")
        app.open(undef, 0, 0)
        s = app.wait("未定義の名前の診断", lambda st: [p for p in problems_of(st, "undef.wgsl") if p["severity"] == 1] and st, 30)
        errs = [p for p in problems_of(s, "undef.wgsl") if p["severity"] == 1]
        c.ok("未定義の名前の行", any(p["line"] == UNDEF_LINE and "missing_name" in p["message"] for p in errs), errs)
        app.open(syntax, 0, 0)
        s = app.wait("構文の誤りの診断", lambda st: [p for p in problems_of(st, "syntax.wgsl") if p["severity"] == 1] and st, 30)
        errs = [p for p in problems_of(s, "syntax.wgsl") if p["severity"] == 1]
        c.ok("構文の誤りの行", any(p["line"] == SYNTAX_LINE for p in errs), errs)
        app.open(compute, 0, 0)
        time.sleep(1.5)
        s = app.state()
        c.ok("@compute のシェーダーも診断だけは通る (誤りなし)", not [p for p in problems_of(s, "compute.wgsl") if p["severity"] == 1], problems_of(s, "compute.wgsl"))

    def preview_ok():
        open_preview(app, ok)
        ps = page_state(app, ok)
        gpu["available"] = not ps.get("failed")
        if not gpu["available"]:
            print(f"  WebGPU は使えない: {ps.get('error')}")
            ok_, txt = run_js(app, "document.getElementById('msg').textContent", ok)
            c.ok("WebGPU が使えないと、わかるメッセージが出る", "WebGPU is not available" in txt or "WebGPU を使えない" in txt, txt)
            return
        print(f"  WebGPU: {ps.get('renderer')} / {ps.get('glVersion')}")
        c.ok("WebGPU が使える", ps.get("backend") == "webgpu", ps)
        c.ok("コンパイルできた", ps.get("ok") and ps.get("hasProgram") and not ps.get("errors"), ps)
        c.ok("fragment の形", ps.get("mode") == "fragment", ps)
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
        c.ok("WebGPU とユニフォームの決まりを書いている", "WebGPU" in txt and "PrestoUniforms" in txt and "@compute" in txt, txt)
        app.shot("u43_preview")

    def controls():
        if not need_gpu("再生と一時停止"):
            return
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
        if not need_gpu("iTime が色に届く"):
            return
        open_preview(app, anim)
        run_js(app, "PrestoShader.pause();PrestoShader.resetTime()", anim)
        time.sleep(0.4)
        p0 = pixel(app, 4, 4, anim)
        c.ok("iTime が色に届く (時間 0 は黒)", p0 is not None and p0[0] <= 3, p0)
        run_js(app, "PrestoShader.play()", anim)
        got = wait_until(lambda: (pixel(app, 4, 4, anim) or [0])[0] > 10, 5)
        c.ok("時間が進むと赤が増える", got, pixel(app, 4, 4, anim))

    def preview_error():
        if not need_gpu("コンパイルエラーの行番号"):
            return
        open_preview(app, bad, expect_ok=False)
        wait_until(lambda: page_state(app, bad).get("errors"), 10)
        ps = page_state(app, bad)
        c.ok("コンパイルできない", ps.get("ok") is False and ps.get("errorsShown"), ps)
        errs = ps.get("errors") or []
        c.ok("エラーの行がエディターの行と同じ", any(e["line"] == BAD_LINE for e in errs), errs)
        ok_, txt = run_js(app, "document.getElementById('errList').textContent", bad)
        c.ok("エラーの一覧に行が出る", str(BAD_LINE) in txt, txt)
        app.shot("u43_preview_error")
        open_preview(app, undef, expect_ok=False)
        wait_until(lambda: page_state(app, undef).get("errors"), 10)
        errs = page_state(app, undef).get("errors") or []
        c.ok("未定義の名前の行", any(e["line"] == UNDEF_LINE and "missing_name" in e["text"] for e in errs), errs)
        open_preview(app, syntax, expect_ok=False)
        wait_until(lambda: page_state(app, syntax).get("errors"), 10)
        errs = page_state(app, syntax).get("errors") or []
        c.ok("構文の誤りの行", any(e["line"] == SYNTAX_LINE for e in errs), errs)

    def preview_own_vertex():
        if not need_gpu("自前の @vertex"):
            return
        open_preview(app, own)
        ps = page_state(app, own)
        c.ok("自前の @vertex で動く", ps.get("ok") and ps.get("hasProgram"), ps)
        got = wait_until(lambda: near(pixel(app, 4, 4, own), (0, 0, 255, 255)), 10)
        c.ok("青く塗られる", got, pixel(app, 4, 4, own))

    def preview_mouse():
        if not need_gpu("iMouse"):
            return
        open_preview(app, mouse)
        run_js(app, "PrestoShader.pause()", mouse)
        # キャンバスの横 1/4、上から 3/4 を押す
        run_js(app, "(function(){var cv=document.getElementById('cv'),r=cv.getBoundingClientRect();"
                    "cv.dispatchEvent(new PointerEvent('pointerdown',{clientX:r.left+r.width*0.25,clientY:r.top+r.height*0.75,pointerId:1,bubbles:true}));return 1})()", mouse)
        got = wait_until(lambda: near(pixel(app, 4, 4, mouse), (64, 191, 0, 255), 4), 10)
        c.ok("iMouse の原点は左上 (横 1/4、上から 3/4 で r=64 g=191)", got, pixel(app, 4, 4, mouse))

    def preview_implicit():
        if not need_gpu("補われるユニフォーム"):
            return
        open_preview(app, implicit)
        ps = page_state(app, implicit)
        c.ok("宣言しなくても presto が使える", ps.get("ok") and ps.get("hasProgram"), ps)
        got = wait_until(lambda: near(pixel(app, 4, 4, implicit), (0, 255, 0, 255)), 10)
        c.ok("緑に塗られる", got, pixel(app, 4, 4, implicit))

    def preview_unavailable_cases():
        # @compute と @fragment が無いものは、理由を伝えてタブを残さない (WebGPU が無くても確認できる)
        for f, label in ((compute, "compute"), (nofrag, "nofrag")):
            app.open(f, 0, 0)
            app.wait("エディターで前面", lambda st, f=f: same(st.get("active"), f) and st, 10)
            app.command("preview.open")
            # ページが理由を返し、開いたタブはすぐ閉じる
            s = app.wait("理由の知らせとタブの片付け", lambda st, f=f: any(n["id"] == "preview" for n in st["notices"]) and not tab_for(st, f) and st, 25)
            c.ok(f"{label}: プレビューのタブは残らない", not tab_for(s, f), s["preview"]["tabs"])
            text = " ".join(n["text"] for n in s["notices"] if n["id"] == "preview")
            if label == "compute":
                c.ok("@compute はプレビューできないと伝える", "cannot be previewed" in text or "プレビューできません" in text, text)
            else:
                c.ok("@fragment が無いと伝える", "no @fragment" in text.lower() or "@fragment の関数がありません" in text, text)

    def live_edit():
        if not need_gpu("編集の反映"):
            return
        app.open(ok, line_of(OK_WGSL, "PLACEHOLDER"), 4)
        app.wait("エディターで前面", lambda st: same(st.get("active"), ok) and st, 10)
        app.type("let unused = 1.0;")
        time.sleep(0.5)
        app.open(ok, line_of(OK_WGSL, "vec4f(1.0, 0.0, 0.0, 1.0)"), 0)
        before = tab_for(app.state(), ok)["pushes"]
        app.command("preview.open")
        app.wait("プレビューが前面", lambda st: tab_for(st, ok)["visible"] and st, 10)
        c.ok("文書は未保存のまま", "let unused" in app.text() and "let unused" not in ok.read_text("utf-8"))
        # 壊れた編集は、直前の絵のままエラーを出す
        app.open(ok, line_of(OK_WGSL, "PLACEHOLDER"), 4)
        app.type(" nonsense")
        time.sleep(0.3)
        app.command("preview.open")
        app.wait("プレビューが前面", lambda st: tab_for(st, ok)["visible"] and st, 10)
        app.wait("ソースが届く", lambda st: tab_for(st, ok)["pushes"] > before and st, 10)
        wait_until(lambda: page_state(app, ok).get("errors"), 10)
        ps = page_state(app, ok)
        c.ok("壊れた編集はエラーになる", ps.get("ok") is False and ps.get("errors"), ps)
        c.ok("エラーの行は壊した行", any(e["line"] == line_of(OK_WGSL, "PLACEHOLDER") + 1 for e in ps.get("errors") or []), ps.get("errors"))
        c.ok("直前に動いていた絵は残る", ps.get("hasProgram") and near(pixel(app, 4, 4, ok), (255, 0, 0, 255)), pixel(app, 4, 4, ok))

    def save_edit():
        # 壊れた編集は、言語サーバーの診断にも出る。保存して、終了のときに確認の画面が出ないようにする
        app.open(ok, 0, 0)
        app.wait("エディターで前面", lambda st: same(st.get("active"), ok) and st, 10)
        s = app.wait("言語サーバーの診断", lambda st: [p for p in problems_of(st, "ok.wgsl") if p["severity"] == 1] and st, 30)
        errs = [p for p in problems_of(s, "ok.wgsl") if p["severity"] == 1]
        c.ok("編集中の誤りが問題に出る", any(p["line"] == line_of(OK_WGSL, "PLACEHOLDER") + 1 for p in errs), errs)
        app.key("Ctrl+S")
        wait_until(lambda: "nonsense" in ok.read_text("utf-8"), 5)
        c.ok("ディスクにも書かれた", "nonsense" in ok.read_text("utf-8"))
        app.shot("u43_after_save")

    def close_tab():
        if not tab_for(app.state(), ok):
            return
        app.ask("preview", action="close", path=str(ok))
        s = app.wait("タブが閉じる", lambda st: not tab_for(st, ok) and st, 10)
        c.ok("プレビューのタブを閉じられる", not tab_for(s, ok))

    c.step("language", language)
    c.step("server", server)
    c.step("diagnostics", diagnostics)
    c.step("preview_ok", preview_ok)
    c.step("controls", controls)
    c.step("preview_anim", preview_anim)
    c.step("preview_error", preview_error)
    c.step("preview_own_vertex", preview_own_vertex)
    c.step("preview_mouse", preview_mouse)
    c.step("preview_implicit", preview_implicit)
    c.step("preview_unavailable_cases", preview_unavailable_cases)
    c.step("live_edit", live_edit)
    c.step("save_edit", save_edit)
    c.step("close_tab", close_tab)
    c.step("閉じる", lambda: app.close(10))

c.finish()
