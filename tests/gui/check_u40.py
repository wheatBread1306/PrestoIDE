"""U40: 音声プレーヤー (WAV を専用のタブで開く、再生・一時停止・シーク・音量、Range 要求、壊れたファイル、外での更新、再起動での復元)。
python tests/gui/check_u40.py --dir build
"""
import json
import math
import struct
import time
import wave
from pathlib import Path

from guilib import App, Checker, make_project, setup

exe, work = setup("u40")
c = Checker()
proj = make_project(work / "proj")
snd = proj / "snd"
snd.mkdir(exist_ok=True)


def save_wav(path, seconds, rate=8000, tone=440.0):
    n = int(seconds * rate)
    with wave.open(str(path), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(b"".join(struct.pack("<h", int(8000 * math.sin(2 * math.pi * tone * i / rate))) for i in range(n)))


def save_long_wav(path, seconds, rate=16000):
    """大きいファイル用 (中身は無音。チャンクごとに書く)。"""
    chunk = b"\x00\x00" * rate
    with wave.open(str(path), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        for _ in range(seconds):
            w.writeframes(chunk)


tone = snd / "tone.wav"
save_wav(tone, 3.0)
other = snd / "other.wav"
save_wav(other, 2.0, tone=880.0)
odd = snd / "a&b'c#1 %20 音.wav"
save_wav(odd, 1.0)
long_wav = snd / "long.wav"
save_long_wav(long_wav, 700)  # 約 22 MB (Range の 1 回の上限 16 MiB を超える)
broken = snd / "broken.mp3"
broken.write_bytes(b"this is not an mp3 at all" * 40)
broken_flac = snd / "broken.flac"
broken_flac.write_bytes(b"fLaC" + b"\x00" * 20)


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


def open_audio(app, path, wait_ok=True):
    app.open(path)
    app.wait("音声タブが開く", lambda st: tab_for(st, path) and st, 10)
    app.wait("プレーヤーの準備", lambda st: (tab_for(st, path)["ready"] or tab_for(st, path)["failed"]) and st, 25)
    if wait_ok:
        wait_until(lambda: page_state(app, path).get("ok"), 15)


def key(app, k, path=None):
    run_js(app, "document.dispatchEvent(new KeyboardEvent('keydown',{key:%s,bubbles:true,cancelable:true}))" % json.dumps(k), path)


def check_open(app):
    open_audio(app, tone)
    s = app.state()
    t = tab_for(s, tone)
    c.ok("音声が専用のタブで開く", t is not None and t["kind"] == "audio" and t["visible"], t)
    c.ok("テキストの文書は増えない", not any(same(x["path"], tone) for x in s["tabs"]), s["tabs"])
    ps = page_state(app)
    c.ok("ページが長さを報告する", ps.get("ok") and abs(ps.get("duration", 0) - 3.0) < 0.1, ps)
    c.ok("メタデータを読み込み済み (readyState >= 1)", ps.get("readyState", 0) >= 1, ps)
    c.ok("開いただけでは再生しない", ps.get("paused") is True and ps.get("currentTime") == 0, ps)
    c.ok("時間の表示", ps.get("durText") == "0:03" and ps.get("curText") == "0:00", ps)
    ok, res = run_js(app, "document.getElementById('title').textContent")
    c.ok("ファイル名を出す", json.loads(res) == "tone.wav", res)
    ok, res = run_js(app, "document.getElementById('meta').textContent")
    c.ok("ファイルの大きさを出す", "KB" in json.loads(res), res)
    time.sleep(1)
    app.shot("u40_audio")
    app.open(tone)
    time.sleep(0.3)
    c.ok("同じファイルは 1 枚だけ", len(app.state()["media"]["tabs"]) == 1)


def check_play(app):
    run_js(app, "PrestoMedia.play()")
    started = wait_until(lambda: page_state(app).get("paused") is False and page_state(app).get("currentTime", 0) > 0.05, 8)
    ps = page_state(app)
    c.ok("再生が進む", started, ps)
    run_js(app, "PrestoMedia.pause()")
    time.sleep(0.2)
    ps = page_state(app)
    t0 = ps.get("currentTime")
    time.sleep(0.5)
    ps = page_state(app)
    c.ok("一時停止で止まる", ps.get("paused") is True and abs(ps.get("currentTime") - t0) < 0.01, ps)
    # キー操作
    key(app, " ")
    c.ok("Space で再生", wait_until(lambda: page_state(app).get("paused") is False, 5), page_state(app))
    key(app, " ")
    c.ok("Space で一時停止", wait_until(lambda: page_state(app).get("paused") is True, 5), page_state(app))
    run_js(app, "PrestoMedia.seek(0)")
    wait_until(lambda: page_state(app).get("currentTime") == 0, 3)
    key(app, "ArrowRight")
    ok = wait_until(lambda: abs(page_state(app).get("currentTime", 0) - 3.0) < 0.1 or page_state(app).get("currentTime", 0) > 2.0, 5)
    c.ok("→ キーで進む (長さを超えない)", ok and page_state(app)["currentTime"] <= 3.05, page_state(app))
    run_js(app, "PrestoMedia.seek(1)")
    key(app, "ArrowLeft")
    ok = wait_until(lambda: abs(page_state(app).get("currentTime", 9) - 0.0) < 0.1, 5)
    c.ok("← キーで戻る (0 未満にならない)", ok, page_state(app))
    run_js(app, "PrestoMedia.setVolume(0.5)")
    key(app, "ArrowUp")
    ps = page_state(app)
    c.ok("↑ キーで音量が上がる", abs(ps["volume"] - 0.6) < 0.02, ps)
    key(app, "ArrowDown")
    key(app, "ArrowDown")
    ps = page_state(app)
    c.ok("↓ キーで音量が下がる", abs(ps["volume"] - 0.4) < 0.02, ps)
    run_js(app, "PrestoMedia.setVolume(1)")
    ok, res = run_js(app, "document.getElementById('bMute').click(); String(document.getElementById('a').muted)")
    c.ok("ミュートボタン", json.loads(res) == "true", res)
    run_js(app, "document.getElementById('bMute').click()")
    ok, res = run_js(app, "document.getElementById('bPlay').click(); 1")
    c.ok("再生ボタン", wait_until(lambda: page_state(app).get("paused") is False, 5), page_state(app))
    run_js(app, "PrestoMedia.pause()")


def check_seek_bar(app):
    run_js(app, "PrestoMedia.pause();PrestoMedia.seek(0)")
    wait_until(lambda: page_state(app).get("currentTime") == 0, 3)
    run_js(app, "var s=document.getElementById('seek');s.value=500;s.dispatchEvent(new Event('input',{bubbles:true}));s.dispatchEvent(new Event('change',{bubbles:true}))")
    ok = wait_until(lambda: abs(page_state(app).get("currentTime", 0) - 1.5) < 0.1, 5)
    c.ok("シークバーで移動する", ok, page_state(app))
    ok, res = run_js(app, "document.getElementById('cur').textContent")
    c.ok("現在位置の表示", json.loads(res) == "0:01", res)


def check_range(app):
    # 仮想ホストが Range に答えないと seekable が空になり、シークできない (ページは別のオリジンなので fetch では確かめられない)
    ps = page_state(app, tone)
    c.ok("シークできる範囲が全体になる (Range に答えている)", abs(ps.get("seekableEnd", 0) - 3.0) < 0.1, ps)


def check_long_seek(app):
    open_audio(app, long_wav)
    ps = page_state(app, long_wav)
    c.ok("大きいファイルでも長さが分かる", ps.get("ok") and abs(ps.get("duration", 0) - 700) < 1 and ps.get("seekableEnd", 0) > 699, ps)
    run_js(app, "PrestoMedia.seek(600)", long_wav)
    ok = wait_until(lambda: abs(page_state(app, long_wav).get("currentTime", 0) - 600) < 1 and page_state(app, long_wav).get("readyState", 0) >= 2, 15)
    ps = page_state(app, long_wav)
    c.ok("大きいファイルの後ろへシークできる", ok, ps)
    run_js(app, "PrestoMedia.seek(5)", long_wav)
    ok = wait_until(lambda: abs(page_state(app, long_wav).get("currentTime", 0) - 5) < 1, 15)
    c.ok("前へも戻れる", ok, page_state(app, long_wav))
    ok, res = run_js(app, "document.getElementById('durText')||document.getElementById('dur').textContent", long_wav)
    c.ok("長い時間の書き方 (11:40)", json.loads(res) == "11:40", res)


def check_name_escape(app):
    open_audio(app, odd)
    ok, res = run_js(app, "document.getElementById('title').textContent", odd)
    c.ok("記号の入ったファイル名がそのまま表示される", json.loads(res) == odd.name, res)
    ok, res = run_js(app, "document.title", odd)
    c.ok("題もファイル名", json.loads(res) == odd.name, res)
    c.ok("音声も読める", abs(page_state(app, odd).get("duration", 0) - 1.0) < 0.1, page_state(app, odd))


def check_broken(app):
    for p in (broken, broken_flac):
        open_audio(app, p, wait_ok=False)
        wait_until(lambda: page_state(app, p).get("error") == "decode", 10)
        ps = page_state(app, p)
        c.ok(f"{p.name}: 壊れた音声はエラーにする", not ps.get("ok") and ps.get("error") == "decode", ps)
        ok, res = run_js(app, "document.getElementById('msg').style.display + ':' + document.getElementById('msg').textContent.length", p)
        c.ok(f"{p.name}: 分かるメッセージを出す", json.loads(res).startswith("flex:") and not json.loads(res).endswith(":0"), res)
    run_js(app, "document.dispatchEvent(new KeyboardEvent('keydown',{key:' ',bubbles:true}))", broken)
    time.sleep(0.2)
    c.ok("エラーのときは操作しても落ちない", app.proc.poll() is None)


def check_reload(app):
    app.open(other)
    app.wait("音声を前に", lambda st: tab_for(st, other) and tab_for(st, other)["visible"] and st, 5)
    wait_until(lambda: page_state(app, other).get("ok"), 15)
    c.ok("最初の長さ", abs(page_state(app, other)["duration"] - 2.0) < 0.1, page_state(app, other))
    run_js(app, "PrestoMedia.seek(1)", other)
    wait_until(lambda: abs(page_state(app, other).get("currentTime", 0) - 1) < 0.1, 5)
    save_wav(other, 5.0, tone=880.0)
    ok = wait_until(lambda: abs(page_state(app, other).get("duration", 0) - 5.0) < 0.1 and page_state(app, other).get("ok"), 10)
    ps = page_state(app, other)
    c.ok("外で変えると読み直す", ok, ps)
    c.ok("読み直しても再生は始まらない", ps.get("paused") is True, ps)
    c.ok("再生位置を保つ", abs(ps.get("currentTime", 0) - 1.0) < 0.3, ps)
    t = tab_for(app.state(), other)
    c.ok("読み直しの回数が増える", t["reloads"] >= 1, t)


def check_readonly_and_close(app):
    s = app.state()
    c.ok("文書は変更なしのまま", not any(t["dirty"] for t in s["tabs"]), s["tabs"])
    app.open(tone)
    app.wait("音声を前に", lambda st: tab_for(st, tone)["visible"] and st, 5)
    run_js(app, "PrestoMedia.play()", tone)
    wait_until(lambda: page_state(app, tone).get("paused") is False, 5)
    app.key("Ctrl+F4")
    s = app.wait("タブを閉じる", lambda st: not tab_for(st, tone) and st, 5)
    c.ok("再生中でも保存の確認なしで閉じる", tab_for(s, tone) is None)
    time.sleep(0.5)
    c.ok("閉じても生きている", app.proc.poll() is None)


def check_restore_setup(app):
    for p in (long_wav, odd, broken, broken_flac):
        app.ask("media", action="close", path=str(p))
    app.open(proj / "src/main.cpp", 0, 0)
    open_audio(app, other)
    open_audio(app, tone)
    run_js(app, "PrestoMedia.play()", tone)  # 再生中のまま終了する
    wait_until(lambda: page_state(app, tone).get("paused") is False, 5)


def check_restored(app):
    s = app.wait("前回の音声タブが戻る", lambda st: len(st["media"]["tabs"]) >= 2 and st, 20)
    paths = [t["path"] for t in s["media"]["tabs"]]
    c.ok("再起動で音声のタブが戻る", any(same(p, other) for p in paths) and any(same(p, tone) for p in paths), paths)
    c.ok("閉じたものは戻らない", len(paths) == 2, paths)
    front = [t for t in s["media"]["tabs"] if t["visible"]]
    c.ok("前面だった 1 枚が前に出ている", len(front) == 1 and same(front[0]["path"], tone), front)
    wait_until(lambda: page_state(app, tone).get("ok"), 20)
    ps = page_state(app, tone)
    c.ok("戻ったタブはプレーヤーを出す", ps.get("ok") and abs(ps.get("duration", 0) - 3.0) < 0.1, ps)
    time.sleep(1)
    ps = page_state(app, tone)
    c.ok("復元では再生しない", ps.get("paused") is True and ps.get("currentTime") == 0, ps)


with App(exe, work / "data1", proj, shots=work) as app:
    c.step("open", lambda: check_open(app))
    c.step("play", lambda: check_play(app))
    c.step("seek_bar", lambda: check_seek_bar(app))
    c.step("range", lambda: check_range(app))
    c.step("long_seek", lambda: check_long_seek(app))
    c.step("name_escape", lambda: check_name_escape(app))
    c.step("broken", lambda: check_broken(app))
    c.step("reload", lambda: check_reload(app))
    c.step("readonly_and_close", lambda: check_readonly_and_close(app))
    c.step("restore_setup", lambda: check_restore_setup(app))
    c.step("close_app", lambda: c.ok("終了", app.close(timeout=15) == 0))

with App(exe, work / "data1", proj, shots=work) as app:
    c.step("restored", lambda: check_restored(app))
    c.step("close_app2", lambda: c.ok("終了", app.close(timeout=15) == 0))

c.finish()
