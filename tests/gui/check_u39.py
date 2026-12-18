"""U39: 画像ビューア (PNG/GIF/SVG/BMP を専用のタブで開く、拡大縮小、読めない画像、外での更新、再起動での復元)。
python tests/gui/check_u39.py --dir build
"""
import json
import struct
import time
import zlib
from pathlib import Path

from guilib import App, Checker, make_project, save_png, setup

exe, work = setup("u39")
c = Checker()
proj = make_project(work / "proj")
img = proj / "img"
img.mkdir(exist_ok=True)

png_w, png_h = 64, 32
png = img / "dot.png"
save_png(png, png_w, png_h, bytes([0xF5, 0xA8, 0x56, 0xFF] * (png_w * png_h)))

gif = img / "one.gif"
gif.write_bytes(bytes.fromhex("474946383961010001008000000000000000ffffff21f9040100000000"
                              "2c00000000010001000002024401003b"))

svg = img / "shape.svg"
svg.write_text('<svg xmlns="http://www.w3.org/2000/svg" width="120" height="80"><rect width="120" height="80" fill="#3574f0"/></svg>',
               "utf-8")

bmp = img / "tiny.bmp"
rows = b"".join(bytes([200, 100, 50] * 2) + b"\x00\x00" for _ in range(2))  # 2x2、24bit、行は 4 バイト境界
bmp.write_bytes(b"BM" + struct.pack("<IHHI", 54 + len(rows), 0, 0, 54) +
                struct.pack("<IiiHHIIiiII", 40, 2, 2, 1, 24, 0, len(rows), 2835, 2835, 0, 0) + rows)

broken = img / "broken.png"
broken.write_bytes(b"this is not a png at all")

odd = img / "a&b'c#1 %20 画像.png"  # Windows のファイル名に < > " は使えない。HTML のエスケープは単体テストで確かめる
save_png(odd, 8, 4, bytes([0x20, 0x90, 0x40, 0xFF] * 32))


def save_big(path, w, h):
    raw = b"".join(b"\x00" + bytes([30, 120, 200, 255]) * w for _ in range(h))
    def chunk(kind, data):
        body = kind + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) +
                     chunk(b"IDAT", zlib.compress(raw, 1)) + chunk(b"IEND", b""))


big = img / "big.png"
save_big(big, 4000, 3000)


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
    seq = app.ask("media", **args)["seq"]
    s = app.wait("メディアのスクリプト完了", lambda st: st["media"]["scriptSeq"] >= seq and st, timeout)
    return s["media"]["scriptOk"], s["media"]["scriptResult"]


def page_state(app, path=None):
    ok, res = run_js(app, "PrestoMedia.state()", path)
    return json.loads(json.loads(res)) if ok and res else {}


def tab_for(s, path):
    return next((t for t in s["media"]["tabs"] if same(t["path"], path)), None)


def open_image(app, path, wait_ok=True):
    app.open(path)
    app.wait("画像タブが開く", lambda st: tab_for(st, path) and st, 10)
    app.wait("ビューアの準備", lambda st: (tab_for(st, path)["ready"] or tab_for(st, path)["failed"]) and st, 25)
    if wait_ok:
        wait_until(lambda: page_state(app, path).get("w", 0) > 0, 15)


def check_open(app):
    open_image(app, png)
    s = app.state()
    t = tab_for(s, png)
    c.ok("画像が専用のタブで開く", t is not None and t["kind"] == "image" and t["visible"], t)
    c.ok("テキストの文書は増えない", not any(same(x["path"], png) for x in s["tabs"]), s["tabs"])
    tool = [x for g in s["groups"] for x in g["tabs"] if x.get("id") == "media:" + str(png)]
    c.ok("ツールのタブとして並ぶ (題はファイル名)", tool and tool[0]["title"] == "dot.png" and tool[0]["active"], tool)
    ps = page_state(app)
    c.ok("ページが画像の大きさを報告する", ps.get("ok") and ps.get("w") == png_w and ps.get("h") == png_h, ps)
    c.ok("最初は全体表示", ps.get("mode") == "fit" and abs(ps.get("scale", 0) - 1.0) < 1e-6, ps)
    ok, res = run_js(app, "document.getElementById('dims').textContent")
    c.ok("ピクセルの大きさを出す", "64" in res and "32" in res and "px" in res, res)
    ok, res = run_js(app, "document.getElementById('fsize').textContent")
    c.ok("ファイルの大きさを出す", ok and ("B" in res), res)
    time.sleep(1)
    app.shot("u39_png")

    # もう一度開いても、タブは増えない
    app.open(png)
    time.sleep(0.3)
    c.ok("同じファイルは 1 枚だけ", len(app.state()["media"]["tabs"]) == 1)


def check_zoom(app):
    run_js(app, "PrestoMedia.zoomIn()")
    ps = page_state(app)
    c.ok("拡大 (+)", ps["mode"] == "free" and abs(ps["scale"] - 1.25) < 1e-3, ps)
    run_js(app, "PrestoMedia.zoomOut();PrestoMedia.zoomOut()")
    ps = page_state(app)
    c.ok("縮小 (-)", abs(ps["scale"] - 0.8) < 1e-3, ps)
    run_js(app, "PrestoMedia.actual()")
    ps = page_state(app)
    c.ok("100%", ps["mode"] == "free" and abs(ps["scale"] - 1.0) < 1e-6, ps)
    run_js(app, "PrestoMedia.fit()")
    ps = page_state(app)
    c.ok("全体に戻す", ps["mode"] == "fit", ps)

    # ホイール (Ctrl なしでも拡大)、キー、ボタン
    run_js(app, "document.getElementById('stage').dispatchEvent(new WheelEvent('wheel',{deltaY:-120,clientX:20,clientY:20,cancelable:true,bubbles:true}))")
    ps = page_state(app)
    c.ok("ホイールで拡大", ps["mode"] == "free" and ps["scale"] > 1.2, ps)
    run_js(app, "document.dispatchEvent(new KeyboardEvent('keydown',{key:'-',bubbles:true}))")
    ps2 = page_state(app)
    c.ok("- キーで縮小", ps2["scale"] < ps["scale"], (ps["scale"], ps2["scale"]))
    run_js(app, "document.dispatchEvent(new KeyboardEvent('keydown',{key:'0',bubbles:true}))")
    c.ok("0 キーで全体", page_state(app)["mode"] == "fit")
    run_js(app, "document.getElementById('bActual').click()")
    c.ok("100% ボタン", abs(page_state(app)["scale"] - 1.0) < 1e-6)
    run_js(app, "document.getElementById('bFit').click()")
    c.ok("全体ボタン", page_state(app)["mode"] == "fit")
    for _ in range(30):
        run_js(app, "PrestoMedia.zoomIn()")
    c.ok("拡大の上限", page_state(app)["scale"] <= 32.0 + 1e-6, page_state(app)["scale"])
    run_js(app, "PrestoMedia.fit()")


def check_formats(app):
    for path, w, h in [(gif, 1, 1), (svg, 120, 80), (bmp, 2, 2)]:
        open_image(app, path)
        ps = page_state(app, path)
        c.ok(f"{path.name} が開く", ps.get("ok") and ps.get("w") == w and ps.get("h") == h, ps)
    app.shot("u39_svg")


def check_name_escape(app):
    open_image(app, odd)
    ok, res = run_js(app, "document.getElementById('name').textContent", odd)
    c.ok("記号の入ったファイル名がそのまま表示される", json.loads(res) == odd.name, res)
    ok, res = run_js(app, "document.title", odd)
    c.ok("題もファイル名", json.loads(res) == odd.name, res)
    c.ok("画像も読める", page_state(app, odd).get("w") == 8)


def check_broken(app):
    open_image(app, broken, wait_ok=False)
    wait_until(lambda: page_state(app, broken).get("error") == "decode", 10)
    ps = page_state(app, broken)
    c.ok("壊れた画像はエラーにする", not ps.get("ok") and ps.get("error") == "decode", ps)
    ok, res = run_js(app, "document.getElementById('msg').style.display + ':' + document.getElementById('msg').textContent.length", broken)
    c.ok("分かるメッセージを出す", json.loads(res).startswith("flex:") and not json.loads(res).endswith(":0"), res)


def check_big(app):
    t0 = time.time()
    app.open(big)
    worst = app.max_stall_ms(2.0)
    c.ok("大きい画像でも UI が止まらない", worst < 800, f"{worst:.0f} ms")
    app.wait("大きい画像の準備", lambda st: tab_for(st, big) and tab_for(st, big)["ready"] and st, 25)
    ok = wait_until(lambda: page_state(app, big).get("w") == 4000, 30)
    ps = page_state(app, big)
    c.ok("大きい画像を全体表示にする", ok and ps["h"] == 3000 and ps["mode"] == "fit" and ps["scale"] < 1, ps)


def check_reload(app):
    app.open(png)
    app.wait("画像を前に", lambda st: tab_for(st, png)["visible"] and st, 5)
    save_png(png, 20, 10, bytes([10, 200, 10, 255] * 200))
    ok = wait_until(lambda: page_state(app, png).get("w") == 20, 10)
    ps = page_state(app, png)
    c.ok("外で変えると読み直す", ok and ps["h"] == 10, ps)
    t = tab_for(app.state(), png)
    c.ok("読み直しの回数が増える", t["reloads"] >= 1, t)
    png.unlink()
    ok = wait_until(lambda: page_state(app, png).get("error") == "decode", 10)
    c.ok("消えたファイルは読めない表示にする", ok, page_state(app, png))
    save_png(png, png_w, png_h, bytes([0xF5, 0xA8, 0x56, 0xFF] * (png_w * png_h)))
    ok = wait_until(lambda: page_state(app, png).get("w") == png_w, 10)
    c.ok("戻ると、また表示される", ok, page_state(app, png))


def check_readonly_and_close(app):
    s = app.state()
    c.ok("文書は変更なしのまま", not any(t["dirty"] for t in s["tabs"]), s["tabs"])
    app.open(png)
    app.wait("画像を前に", lambda st: tab_for(st, png)["visible"] and st, 5)
    app.key("Ctrl+F4")
    s = app.wait("タブを閉じる", lambda st: not tab_for(st, png) and st, 5)
    c.ok("保存の確認なしで閉じる", tab_for(s, png) is None)
    c.ok("閉じても生きている", app.proc.poll() is None)


def check_restore_setup(app):
    for p in (bmp, odd, broken, big):
        app.ask("media", action="close", path=str(p))
    app.open(proj / "src/main.cpp", 0, 0)
    open_image(app, svg)
    open_image(app, gif)


def check_restored(app):
    s = app.wait("前回の画像タブが戻る", lambda st: len(st["media"]["tabs"]) >= 2 and st, 20)
    paths = [t["path"] for t in s["media"]["tabs"]]
    c.ok("再起動で画像のタブが戻る", any(same(p, svg) for p in paths) and any(same(p, gif) for p in paths), paths)
    c.ok("閉じた画像は戻らない", len(paths) == 2, paths)
    front = [t for t in s["media"]["tabs"] if t["visible"]]
    c.ok("前面だった 1 枚が前に出ている", len(front) == 1 and same(front[0]["path"], gif), front)
    wait_until(lambda: page_state(app, gif).get("ok"), 20)
    c.ok("戻ったタブも画像を出す", page_state(app, gif).get("w") == 1, page_state(app, gif))


with App(exe, work / "data1", proj, shots=work) as app:
    c.step("open", lambda: check_open(app))
    c.step("zoom", lambda: check_zoom(app))
    c.step("formats", lambda: check_formats(app))
    c.step("name_escape", lambda: check_name_escape(app))
    c.step("broken", lambda: check_broken(app))
    c.step("big", lambda: check_big(app))
    c.step("reload", lambda: check_reload(app))
    c.step("readonly_and_close", lambda: check_readonly_and_close(app))
    c.step("restore_setup", lambda: check_restore_setup(app))
    c.step("close_app", lambda: c.ok("終了", app.close(timeout=15) == 0))

with App(exe, work / "data1", proj, shots=work) as app:
    c.step("restored", lambda: check_restored(app))
    c.step("close_app2", lambda: c.ok("終了", app.close(timeout=15) == 0))

c.finish()
