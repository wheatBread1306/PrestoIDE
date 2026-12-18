"""U41: 動画プレーヤー (mp4 / webm を専用のタブで開く、再生・シーク・音量・速度・全画面、大きいファイルの Range、
対応外の形式、壊れたファイル、外での更新、再起動での復元)。テスト用の動画は ffmpeg で一時フォルダに作る (リポジトリには入れない)。
python tests/gui/check_u41.py --dir build
"""
import glob
import json
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path

from guilib import App, Checker, make_project, setup

exe, work = setup("u41")
c = Checker()


def find_ffmpeg():
    p = shutil.which("ffmpeg")
    if p:
        return p
    pattern = os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\WinGet\Packages\Gyan.FFmpeg*\**\bin\ffmpeg.exe")
    hits = glob.glob(pattern, recursive=True)
    return hits[0] if hits else None


ffmpeg = find_ffmpeg()
if not ffmpeg:
    print("ffmpeg が見つからないので、動画のテストを実行できません")
    sys.exit(2)

proj = make_project(work / "proj")
vid = proj / "vid"
vid.mkdir(exist_ok=True)


def make(path, seconds, size="160x120", vcodec=("-c:v", "libx264", "-pix_fmt", "yuv420p"), acodec=("-c:a", "aac"), audio=True, extra=()):
    cmd = [ffmpeg, "-y", "-v", "error", "-f", "lavfi", "-i", f"testsrc=size={size}:rate=15:duration={seconds}"]
    if audio:
        cmd += ["-f", "lavfi", "-i", f"sine=frequency=440:duration={seconds}"]
    cmd += list(vcodec)
    if audio:
        cmd += list(acodec)
    cmd += list(extra) + [str(path)]
    subprocess.run(cmd, check=True)


mp4 = vid / "clip.mp4"
make(mp4, 3)
webm = vid / "clip.webm"
make(webm, 2, vcodec=("-c:v", "libvpx", "-b:v", "200k"), acodec=("-c:a", "libvorbis"))
other = vid / "other.mp4"
make(other, 2)
odd = vid / "a&b'c#1 %20 動.mp4"
make(odd, 1)
silent = vid / "silent.mp4"
make(silent, 2, audio=False)
# 大きい動画 (ノイズで 16 MiB を超える)。-g 30 でキーフレームを多くして、後ろへシークできるようにする
big = vid / "big.mp4"
make(big, 120, size="640x360", vcodec=("-c:v", "libx264", "-pix_fmt", "yuv420p", "-crf", "18", "-g", "30", "-vf", "noise=alls=60:allf=t+u"),
     extra=("-movflags", "+faststart"))
mkv = vid / "movie.mkv"
make(mkv, 2, vcodec=("-c:v", "libx264", "-pix_fmt", "yuv420p"))
# 映像だけ Chromium が持たないコーデック (MPEG-4 part 2) で、音声は読める
novideo = vid / "audioonly.mp4"
make(novideo, 2, vcodec=("-c:v", "mpeg4"), acodec=("-c:a", "aac"))
# H.265 の mov。コーデックの拡張が入っていないと再生できない (入っていれば再生できる。どちらでも黙って止まらないことを見る)
hevc = vid / "hevc.mov"
make(hevc, 2, vcodec=("-c:v", "libx265", "-pix_fmt", "yuv420p", "-x265-params", "log-level=none"))
broken = vid / "broken.mp4"
broken.write_bytes(b"this is not a video at all" * 40)
trunc = vid / "trunc.webm"
trunc.write_bytes(webm.read_bytes()[:700])  # ヘッダーの途中で切れている
c.ok("テスト用の動画が作れた", all(p.stat().st_size > 0 for p in (mp4, webm, big, mkv)), [p.stat().st_size for p in (mp4, webm, big, mkv)])
c.ok("大きい動画は 16 MiB 以上", big.stat().st_size > 16 * 1024 * 1024, big.stat().st_size)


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


def open_video(app, path, wait_ok=True):
    app.open(path)
    app.wait("動画タブが開く", lambda st: tab_for(st, path) and st, 10)
    app.wait("プレーヤーの準備", lambda st: (tab_for(st, path)["ready"] or tab_for(st, path)["failed"]) and st, 25)
    if wait_ok:
        wait_until(lambda: page_state(app, path).get("ok"), 20)


def key(app, k, path=None):
    run_js(app, "document.dispatchEvent(new KeyboardEvent('keydown',{key:%s,bubbles:true,cancelable:true}))" % json.dumps(k), path)


def check_open(app):
    open_video(app, mp4)
    s = app.state()
    t = tab_for(s, mp4)
    c.ok("動画が専用のタブで開く", t is not None and t["kind"] == "video" and t["visible"], t)
    c.ok("テキストの文書は増えない", not any(same(x["path"], mp4) for x in s["tabs"]), s["tabs"])
    ps = page_state(app)
    c.ok("ページが長さを報告する", ps.get("ok") and abs(ps.get("duration", 0) - 3.0) < 0.3, ps)
    ex = ps.get("extra", {})
    c.ok("解像度を読む (160x120)", ex.get("width") == 160 and ex.get("height") == 120, ex)
    c.ok("開いただけでは再生しない", ps.get("paused") is True and ps.get("currentTime") == 0, ps)
    ok, res = run_js(app, "document.getElementById('title').textContent")
    c.ok("ファイル名を出す", json.loads(res) == "clip.mp4", res)
    ok, res = run_js(app, "document.getElementById('meta').textContent")
    c.ok("ファイルの大きさと解像度を出す", "KB" in json.loads(res) and "160 \u00d7 120 px" in json.loads(res), res)
    time.sleep(1)
    app.shot("u41_video")
    app.open(mp4)
    time.sleep(0.3)
    c.ok("同じファイルは 1 枚だけ", len(app.state()["media"]["tabs"]) == 1)


def check_webm_and_silent(app):
    open_video(app, webm)
    ps = page_state(app, webm)
    c.ok("webm (VP8) が開く", ps.get("ok") and abs(ps.get("duration", 0) - 2.0) < 0.3, ps)
    open_video(app, silent)
    ps = page_state(app, silent)
    c.ok("音声の無い動画も開く", ps.get("ok") and ps.get("extra", {}).get("width") == 160, ps)
    app.ask("media", action="close", path=str(silent))


def check_play(app):
    open_video(app, mp4)
    run_js(app, "PrestoMedia.play()", mp4)
    started = wait_until(lambda: page_state(app, mp4).get("paused") is False and page_state(app, mp4).get("currentTime", 0) > 0.05, 8)
    c.ok("再生が進む", started, page_state(app, mp4))
    run_js(app, "PrestoMedia.pause()", mp4)
    time.sleep(0.2)
    t0 = page_state(app, mp4).get("currentTime")
    time.sleep(0.5)
    ps = page_state(app, mp4)
    c.ok("一時停止で止まる", ps.get("paused") is True and abs(ps.get("currentTime") - t0) < 0.01, ps)
    key(app, " ", mp4)
    c.ok("Space で再生", wait_until(lambda: page_state(app, mp4).get("paused") is False, 5), page_state(app, mp4))
    key(app, " ", mp4)
    c.ok("Space で一時停止", wait_until(lambda: page_state(app, mp4).get("paused") is True, 5), page_state(app, mp4))
    # 映像のクリックで再生 / 一時停止
    run_js(app, "document.getElementById('stage').click()", mp4)
    c.ok("映像のクリックで再生", wait_until(lambda: page_state(app, mp4).get("paused") is False, 5), page_state(app, mp4))
    run_js(app, "document.getElementById('stage').click()", mp4)
    c.ok("もう一度クリックで一時停止", wait_until(lambda: page_state(app, mp4).get("paused") is True, 5), page_state(app, mp4))
    run_js(app, "PrestoMedia.seek(1)", mp4)
    wait_until(lambda: abs(page_state(app, mp4).get("currentTime", 0) - 1) < 0.1, 5)
    key(app, "ArrowRight", mp4)
    c.ok("→ キーで 5 秒進む (長さを超えない)", wait_until(lambda: page_state(app, mp4).get("currentTime", 0) > 2.5, 5) and page_state(app, mp4)["currentTime"] <= 3.1, page_state(app, mp4))
    key(app, "ArrowLeft", mp4)
    c.ok("← キーで戻る (0 未満にならない)", wait_until(lambda: abs(page_state(app, mp4).get("currentTime", 9)) < 0.1, 5), page_state(app, mp4))
    run_js(app, "PrestoMedia.setVolume(0.5)", mp4)
    key(app, "ArrowUp", mp4)
    c.ok("↑ キーで音量が上がる", abs(page_state(app, mp4)["volume"] - 0.6) < 0.02, page_state(app, mp4))
    key(app, "ArrowDown", mp4)
    key(app, "ArrowDown", mp4)
    c.ok("↓ キーで音量が下がる", abs(page_state(app, mp4)["volume"] - 0.4) < 0.02, page_state(app, mp4))
    key(app, "m", mp4)
    c.ok("M でミュート", page_state(app, mp4).get("muted") is True, page_state(app, mp4))
    key(app, "M", mp4)
    c.ok("もう一度 M で解除", page_state(app, mp4).get("muted") is False, page_state(app, mp4))
    run_js(app, "document.getElementById('bMute').click()", mp4)
    c.ok("ミュートボタン", page_state(app, mp4).get("muted") is True, page_state(app, mp4))
    run_js(app, "document.getElementById('bMute').click()", mp4)
    run_js(app, "var s=document.getElementById('seek');s.value=500;s.dispatchEvent(new Event('input',{bubbles:true}));s.dispatchEvent(new Event('change',{bubbles:true}))", mp4)
    c.ok("シークバーで移動する", wait_until(lambda: abs(page_state(app, mp4).get("currentTime", 0) - 1.5) < 0.2, 5), page_state(app, mp4))
    ok, res = run_js(app, "document.getElementById('cur').textContent", mp4)
    c.ok("現在位置の表示", json.loads(res) == "0:01", res)
    # 速度
    run_js(app, "document.getElementById('bSpeed').click()", mp4)
    ex = page_state(app, mp4).get("extra", {})
    c.ok("速度ボタンで 1.25x", abs(ex.get("speed", 0) - 1.25) < 0.001, ex)
    run_js(app, "document.getElementById('bSpeed').click();document.getElementById('bSpeed').click();document.getElementById('bSpeed').click()", mp4)
    ex = page_state(app, mp4).get("extra", {})
    c.ok("速度は 2x の次に 0.5x へ戻る", abs(ex.get("speed", 0) - 0.5) < 0.001, ex)
    run_js(app, "document.getElementById('bSpeed').click()", mp4)
    ok, res = run_js(app, "document.getElementById('bPlay').click(); 1", mp4)
    c.ok("再生ボタン", wait_until(lambda: page_state(app, mp4).get("paused") is False, 5), page_state(app, mp4))
    run_js(app, "PrestoMedia.pause()", mp4)


def check_fullscreen(app):
    key(app, "f", mp4)
    ok = wait_until(lambda: page_state(app, mp4).get("extra", {}).get("fullscreen") is True, 5)
    c.ok("F で全画面 (または代わりの表示) に入る", ok, page_state(app, mp4))
    ok, res = run_js(app, "String(!!document.fullscreenElement) + ':' + String(document.body.classList.contains('cinema'))", mp4)
    print("  fullscreen API / fallback:", res)
    key(app, "f", mp4)
    c.ok("F でもとに戻る", wait_until(lambda: page_state(app, mp4).get("extra", {}).get("fullscreen") is False, 5), page_state(app, mp4))


def check_big(app):
    open_video(app, big)
    ps = page_state(app, big)
    c.ok("大きいファイルでも長さが分かる", ps.get("ok") and abs(ps.get("duration", 0) - 120) < 1 and ps.get("seekableEnd", 0) > 119, ps)
    run_js(app, "PrestoMedia.seek(100)", big)
    ok = wait_until(lambda: abs(page_state(app, big).get("currentTime", 0) - 100) < 1 and page_state(app, big).get("readyState", 0) >= 2, 20)
    c.ok("大きい動画の後ろへシークできる (Range)", ok, page_state(app, big))
    run_js(app, "PrestoMedia.play()", big)
    ok = wait_until(lambda: page_state(app, big).get("currentTime", 0) > 100.3, 10)
    c.ok("後ろの位置から再生できる", ok, page_state(app, big))
    run_js(app, "PrestoMedia.pause();PrestoMedia.seek(5)", big)
    c.ok("前へも戻れる", wait_until(lambda: abs(page_state(app, big).get("currentTime", 0) - 5) < 1, 15), page_state(app, big))
    ok, res = run_js(app, "document.getElementById('dur').textContent", big)
    c.ok("時間の書き方 (2:00)", json.loads(res) == "2:00", res)
    app.ask("media", action="close", path=str(big))


def check_name_escape(app):
    open_video(app, odd)
    ok, res = run_js(app, "document.getElementById('title').textContent", odd)
    c.ok("記号の入ったファイル名がそのまま表示される", json.loads(res) == odd.name, res)
    ok, res = run_js(app, "document.title", odd)
    c.ok("題もファイル名", json.loads(res) == odd.name, res)
    c.ok("動画も読める", abs(page_state(app, odd).get("duration", 0) - 1.0) < 0.3, page_state(app, odd))
    app.ask("media", action="close", path=str(odd))


def msg_of(app, p):
    ok, res = run_js(app, "document.getElementById('msg').style.display + ':' + document.getElementById('msg').textContent", p)
    return json.loads(res)


def check_unsupported_and_broken(app):
    open_video(app, mkv, wait_ok=False)
    wait_until(lambda: page_state(app, mkv).get("error") or page_state(app, mkv).get("ok"), 20)
    ps = page_state(app, mkv)
    print("  mkv:", ps.get("ok"), ps.get("error"))
    c.ok("mkv: 再生できないとはっきり示す (またはエラーにならず再生できる)", (not ps.get("ok") and ps.get("error") in ("unsupported", "decode")) or ps.get("ok"), ps)
    if not ps.get("ok"):
        m = msg_of(app, mkv)
        c.ok("mkv: メッセージを出す", m.startswith("flex:") and len(m) > 8, m)
        c.ok("mkv: 形式の対応外として示す", ps.get("error") == "unsupported", ps)
    open_video(app, hevc, wait_ok=False)
    wait_until(lambda: page_state(app, hevc).get("ok") or page_state(app, hevc).get("error"), 20)
    ps = page_state(app, hevc)
    print("  hevc mov:", ps.get("ok"), ps.get("error"), ps.get("extra", {}).get("width"))
    if ps.get("ok") and ps.get("extra", {}).get("width", 0) > 0:
        c.ok("hevc mov: この環境では再生できる", True)
    elif ps.get("ok"):
        c.ok("hevc mov: 映像だけ対応外と知らせる", ps["extra"].get("novideo") is True, ps)
    else:
        c.ok("hevc mov: 対応外のメッセージを出す", ps.get("error") in ("unsupported", "decode") and msg_of(app, hevc).startswith("flex:"), ps)
    for p in (broken, trunc):
        open_video(app, p, wait_ok=False)
        wait_until(lambda: page_state(app, p).get("error"), 20)
        ps = page_state(app, p)
        c.ok(f"{p.name}: 壊れた動画はエラーにする", not ps.get("ok") and ps.get("error") in ("decode", "unsupported"), ps)
        m = msg_of(app, p)
        c.ok(f"{p.name}: 分かるメッセージを出す", m.startswith("flex:") and len(m) > 8, m)
    run_js(app, "document.dispatchEvent(new KeyboardEvent('keydown',{key:' ',bubbles:true}))", broken)
    run_js(app, "document.dispatchEvent(new KeyboardEvent('keydown',{key:'f',bubbles:true}))", broken)
    time.sleep(0.2)
    c.ok("エラーのときは操作しても落ちない", app.proc.poll() is None)
    # 映像だけ対応外
    open_video(app, novideo, wait_ok=False)
    wait_until(lambda: page_state(app, novideo).get("ok") or page_state(app, novideo).get("error"), 20)
    ps = page_state(app, novideo)
    ex = ps.get("extra", {})
    print("  mpeg4 video:", ps.get("ok"), ps.get("error"), ex.get("width"))
    if ps.get("ok"):
        c.ok("映像の列だけ対応外: 知らせる", ex.get("novideo") is True and ex.get("width") == 0, ps)
        ok, res = run_js(app, "document.getElementById('note').style.display", novideo)
        c.ok("映像の列だけ対応外: 注意書きを出す", json.loads(res) == "block", res)
    else:
        c.ok("映像の列が対応外なら、エラーとして示す", ps.get("error") in ("unsupported", "decode") and msg_of(app, novideo).startswith("flex:"), ps)
    for p in (mkv, hevc, broken, trunc, novideo):
        app.ask("media", action="close", path=str(p))


def check_reload(app):
    app.open(other)
    app.wait("動画を前に", lambda st: tab_for(st, other) and tab_for(st, other)["visible"] and st, 5)
    wait_until(lambda: page_state(app, other).get("ok"), 20)
    c.ok("最初の長さ", abs(page_state(app, other)["duration"] - 2.0) < 0.3, page_state(app, other))
    run_js(app, "PrestoMedia.seek(1)", other)
    wait_until(lambda: abs(page_state(app, other).get("currentTime", 0) - 1) < 0.1, 5)
    time.sleep(1.2)
    make(other, 5)
    ok = wait_until(lambda: abs(page_state(app, other).get("duration", 0) - 5.0) < 0.3 and page_state(app, other).get("ok"), 15)
    ps = page_state(app, other)
    c.ok("外で変えると読み直す", ok, ps)
    c.ok("読み直しても再生は始まらない", ps.get("paused") is True, ps)
    c.ok("再生位置を保つ", abs(ps.get("currentTime", 0) - 1.0) < 0.4, ps)
    c.ok("読み直しても解像度を出す", ps.get("extra", {}).get("width") == 160, ps)
    t = tab_for(app.state(), other)
    c.ok("読み直しの回数が増える", t["reloads"] >= 1, t)


def check_readonly_and_close(app):
    s = app.state()
    c.ok("文書は変更なしのまま", not any(t["dirty"] for t in s["tabs"]), s["tabs"])
    app.open(mp4)
    app.wait("動画を前に", lambda st: tab_for(st, mp4)["visible"] and st, 5)
    run_js(app, "PrestoMedia.play()", mp4)
    wait_until(lambda: page_state(app, mp4).get("paused") is False, 5)
    app.key("Ctrl+F4")
    s = app.wait("タブを閉じる", lambda st: not tab_for(st, mp4) and st, 5)
    c.ok("再生中でも保存の確認なしで閉じる", tab_for(s, mp4) is None)
    time.sleep(0.5)
    c.ok("閉じても生きている", app.proc.poll() is None)


def check_restore_setup(app):
    for p in (webm, odd):
        if tab_for(app.state(), p):
            app.ask("media", action="close", path=str(p))
    app.open(proj / "src/main.cpp", 0, 0)
    open_video(app, other)
    open_video(app, mp4)
    run_js(app, "PrestoMedia.play()", mp4)  # 再生中のまま終了する
    wait_until(lambda: page_state(app, mp4).get("paused") is False, 5)


def check_restored(app):
    s = app.wait("前回の動画タブが戻る", lambda st: len(st["media"]["tabs"]) >= 2 and st, 20)
    paths = [t["path"] for t in s["media"]["tabs"]]
    c.ok("再起動で動画のタブが戻る", any(same(p, other) for p in paths) and any(same(p, mp4) for p in paths), paths)
    c.ok("閉じたものは戻らない", len(paths) == 2, paths)
    front = [t for t in s["media"]["tabs"] if t["visible"]]
    c.ok("前面だった 1 枚が前に出ている", len(front) == 1 and same(front[0]["path"], mp4), front)
    wait_until(lambda: page_state(app, mp4).get("ok"), 20)
    ps = page_state(app, mp4)
    c.ok("戻ったタブはプレーヤーを出す", ps.get("ok") and abs(ps.get("duration", 0) - 3.0) < 0.3, ps)
    time.sleep(1)
    ps = page_state(app, mp4)
    c.ok("復元では再生しない", ps.get("paused") is True and ps.get("currentTime") == 0, ps)


with App(exe, work / "data1", proj, shots=work) as app:
    c.step("open", lambda: check_open(app))
    c.step("webm_and_silent", lambda: check_webm_and_silent(app))
    c.step("play", lambda: check_play(app))
    c.step("fullscreen", lambda: check_fullscreen(app))
    c.step("big", lambda: check_big(app))
    c.step("name_escape", lambda: check_name_escape(app))
    c.step("unsupported_and_broken", lambda: check_unsupported_and_broken(app))
    c.step("reload", lambda: check_reload(app))
    c.step("readonly_and_close", lambda: check_readonly_and_close(app))
    c.step("restore_setup", lambda: check_restore_setup(app))
    c.step("close_app", lambda: c.ok("終了", app.close(timeout=15) == 0))

with App(exe, work / "data1", proj, shots=work) as app:
    c.step("restored", lambda: check_restored(app))
    c.step("close_app2", lambda: c.ok("終了", app.close(timeout=15) == 0))

c.finish()
