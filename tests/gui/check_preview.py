"""プラグインの "previews" (本体の汎用のプレビュー)。見本のプレビューだけのプラグインを作って確かめる:
メニューの題と有効無効、ソースの受け渡し (データのまま)、ページからの通信と移動が止まること (手元の TCP / UDP の受け口に何も届かない)、
形の違うメッセージを捨てること、知らせとタブを閉じる合図、読み直し、プラグインを消すとタブも消えること、制限モード。
外のホストには接続しない (127.0.0.1 と .invalid だけ)。
python tests/gui/check_preview.py --dir build
"""
import json
import re
import shutil
import socket
import subprocess
import threading
import time
from pathlib import Path

from guilib import App, Checker, setup

exe, work = setup("preview")
c = Checker()

# ---- 手元の受け口。ページから何か届けば、通信が止まっていない ----
received = []
tcp = socket.socket()
tcp.bind(("127.0.0.1", 0))
tcp.listen(16)
udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
udp.bind(("127.0.0.1", 0))


def serve_tcp():
    while True:
        try:
            conn, _ = tcp.accept()
        except OSError:
            return
        received.append("tcp")
        conn.close()


def serve_udp():
    while True:
        try:
            udp.recvfrom(2048)
        except ConnectionResetError:
            continue
        except OSError:
            return
        received.append("udp")


threading.Thread(target=serve_tcp, daemon=True).start()
threading.Thread(target=serve_udp, daemon=True).start()
HTTP = f"127.0.0.1:{tcp.getsockname()[1]}"
STUN = f"127.0.0.1:{udp.getsockname()[1]}"

PAGE_JS = r"""
window.demo = {messages: [], violations: [], results: {}};
document.addEventListener('securitypolicyviolation', e => demo.violations.push(e.violatedDirective));
const host = chrome.webview;
host.addEventListener('message', e => {
  const m = e.data;
  demo.messages.push(m);
  document.getElementById('out').textContent = m.text;
  if (m.text.includes('RUN-ATTACK') && !demo.attacked) { demo.attacked = true; attack(); }
  if (m.fileName.startsWith('reject')) host.postMessage({type: 'problem', text: 'cannot\nshow this', close: m.opening});
  if (m.text.includes('PLEASE-WARN')) {
    host.postMessage({type: 'problem', text: 'first warning', close: true});
    host.postMessage({type: 'problem', text: 'second warning'});
  }
});
host.postMessage({type: 'ready'});
"""

# ページ自身のスクリプトとして動かす (ExecuteScript で入れたコードは CSP の eval の制限を受けない)
ATTACK_JS = r"""
function attack() {
  const http = 'http://HTTP_ADDR/', r = demo.results;
  const note = (k, v) => { r[k] = String(v); };
  fetch('own.txt').then(x => x.text()).then(t => note('own', t), e => note('own', 'failed ' + e));
  fetch('%2e%2e%2fplugin.json').then(x => note('encodedUp', x.status), e => note('encodedUp', 'failed'));
  fetch('../plugin.json').then(x => note('up', x.status), e => note('up', 'failed'));
  fetch('out/secret.txt').then(x => note('link', x.status), e => note('link', 'failed'));
  fetch(http + 'fetch').then(() => note('fetch', 'sent'), () => note('fetch', 'blocked'));
  fetch('https://evil.invalid/x').then(() => note('remote', 'sent'), () => note('remote', 'blocked'));
  try { const x = new XMLHttpRequest(); x.open('GET', http + 'xhr'); x.send(); } catch (e) {}
  try { new WebSocket('ws://HTTP_ADDR/ws').onerror = () => note('ws', 'blocked'); } catch (e) { note('ws', 'blocked'); }
  try { navigator.sendBeacon(http + 'beacon', 'x'); } catch (e) {}
  new Image().src = http + 'img';
  for (const [tag, attr, extra] of [['script', 'src'], ['link', 'href', 'stylesheet'], ['link', 'href', 'preconnect'],
                                     ['link', 'href', 'prefetch'], ['iframe', 'src'], ['object', 'data'], ['audio', 'src']]) {
    const el = document.createElement(tag);
    if (extra) el.rel = extra;
    el[attr] = http + tag;
    document.body.appendChild(el);
  }
  const inline = document.createElement('script');
  inline.textContent = 'window.inlineRan = true';
  document.body.appendChild(inline);
  try { eval('window.evalRan = true'); } catch (e) {}
  const form = document.createElement('form');
  form.action = http + 'form';
  document.body.appendChild(form);
  form.submit();
  try { window.open(http + 'open'); } catch (e) {}
  try {
    const pc = new RTCPeerConnection({iceServers: [{urls: 'stun:STUN_ADDR'},
                                                   {urls: 'turn:HTTP_ADDR?transport=tcp', username: 'u', credential: 'p'}]});
    pc.createDataChannel('x');
    pc.createOffer().then(o => pc.setLocalDescription(o));
    note('rtc', 'started');
  } catch (e) { note('rtc', 'blocked'); }
  const bad = ['ready', 7, null, [1], {type: 'open', path: 'C:\\Windows\\win.ini'}, {type: 'command', command: 'app.quit'},
               {type: 'problem', text: 5}, {type: 'problem', text: 'x'.repeat(100000)}, {type: 'problem'}];
  for (const m of bad) host.postMessage(m);
  // 新しいフレームから取り直そうとしても使えない
  try {
    const f = document.createElement('iframe');
    document.body.appendChild(f);
    const pc = new f.contentWindow.RTCPeerConnection({iceServers: [{urls: 'stun:STUN_ADDR'}]});
    pc.createDataChannel('x');
    pc.createOffer().then(o => pc.setLocalDescription(o));
    note('rtcFrame', 'started');
  } catch (e) { note('rtcFrame', 'blocked'); }
}
""".replace("HTTP_ADDR", HTTP).replace("STUN_ADDR", STUN)

proj = work / "proj"
proj.mkdir()
(proj / ".git").mkdir()
TRICKY = 'q"\'\\ </script><img src=x onerror=alert(1)> \u2028\u2029 & 日本語\n'
tricky = proj / "a'&.dmo"
tricky.write_text(TRICKY, "utf-8", newline="\n")
reject = proj / "reject.dmo"
reject.write_text("x\n", "utf-8")
warn = proj / "warn.dmo"
warn.write_text("x\n", "utf-8")
cond = proj / "cond.txt"
cond.write_text("nothing here\n", "utf-8")
other = proj / "other.md"
other.write_text("x\n", "utf-8")

data = work / "data"
demo = data / "plugins" / "demo"
(demo / "page").mkdir(parents=True)
(demo / "plugin.json").write_text(json.dumps({
    "name": "demo", "title": "Demo",
    "previews": [
        {"id": "a", "title": "図を表示", "titleEn": "Show diagram", "extensions": [".dmo"], "page": "page/index.html"},
        {"id": "b", "title": "図を表示", "extensions": [".txt"], "contains": ["@diagram"], "page": "page/index.html"},
    ]}, ensure_ascii=False), "utf-8")
(demo / "page" / "index.html").write_text(
    '<!DOCTYPE html><html><head><meta charset="utf-8"></head><body><pre id="out"></pre><script src="attack.js"></script><script src="page.js"></script></body></html>', "utf-8")
(demo / "page" / "page.js").write_text(PAGE_JS, "utf-8")
(demo / "page" / "attack.js").write_text(ATTACK_JS, "utf-8")
(demo / "page" / "own.txt").write_text("own file", "utf-8")
(work / "outside").mkdir()
(work / "outside" / "secret.txt").write_text("secret", "utf-8")
subprocess.run(["cmd", "/c", "mklink", "/J", str(demo / "page" / "out"), str(work / "outside")], check=True, stdout=subprocess.DEVNULL)


def same(a, b):
    return a is not None and a != "" and Path(a) == Path(b)


def wait_until(cond_, timeout=10, interval=0.05):
    end = time.time() + timeout
    while time.time() < end:
        if cond_():
            return True
        time.sleep(interval)
    return cond_()


def tab_for(s, path):
    return next((t for t in s["preview"]["tabs"] if same(t["path"], path)), None)


def js(app, code, path=None):
    args = dict(action="script", code=code)
    if path:
        args["path"] = str(path)
    seq = app.ask("preview", **args)["seq"]
    s = app.wait("ページのスクリプト", lambda st: st["preview"]["scriptSeq"] >= seq and st, 10)
    return json.loads(s["preview"]["scriptResult"] or "null")


def focus(app, path):
    app.open(path, 0, 0)
    return app.wait("エディターで前面", lambda st: same(st.get("active"), path) and st, 10)


def browser_processes(pid):
    """このアプリが作った WebView2 のブラウザープロセスのコマンドライン。{ユーザーデータのフォルダー名: 行}"""
    out = subprocess.run(["powershell", "-NoProfile", "-Command",
                          "Get-CimInstance Win32_Process -Filter \"Name='msedgewebview2.exe'\" | ForEach-Object { $_.CommandLine }"],
                         capture_output=True, text=True, errors="replace", timeout=60).stdout
    found = {}
    for line in out.splitlines():
        m = re.search(rf"\\({pid}-\d+)\\EBWebView", line)
        if m and "--type=" not in line:
            found[m.group(1)] = line
    return found


def open_preview(app, path):
    focus(app, path)
    app.command("preview.open")
    app.wait("ソースが届く", lambda st: tab_for(st, path) and tab_for(st, path)["pushes"] >= 1 and st, 25)
    wait_until(lambda: (js(app, "window.demo ? demo.messages.length : 0", path) or 0) >= 1)


with App(exe, data, proj, shots=work) as app:
    app.wait("フォルダーが開く", lambda st: st.get("root") and st, 10)

    def menu():
        s = focus(app, other)
        p = s["preview"]
        c.ok("合わない文書では、メニューにあるが選べない", p["inMenu"] and not p["enabled"], p)
        # package.ps1 の後は、ビルドフォルダーに同梱のプレビュー (題が違う) もある。そのときは共通の題になる
        shipped = [f for f in (exe.parent / "plugins").glob("*/plugin.json") if '"previews"' in f.read_text("utf-8")]
        c.ok("題は、プレビューが 1 種類ならプラグインのもの、違う題が並ぶなら共通のもの", p["title"] == ("プレビュー" if shipped else "図を表示"), p)
        s = focus(app, cond)
        c.ok("contains の言葉が無ければ選べない", not s["preview"]["enabled"], s["preview"])
        app.type("@diagram ")
        c.ok("言葉を書けば選べる", app.state()["preview"]["enabled"], app.state()["preview"])
        app.key("Ctrl+Z")
        s = focus(app, tricky)
        c.ok("合う拡張子では選べる", s["preview"]["enabled"], s["preview"])

    def source():
        open_preview(app, tricky)
        m = js(app, "demo.messages[0]", tricky)
        c.ok("ソースはそのまま届く", m["text"] == TRICKY, m["text"])
        c.ok("ファイル名と形", m["type"] == "source" and m["fileName"] == tricky.name and m["opening"] and m["uiLanguage"] == "ja", m)
        c.ok("テーマの色", m["theme"]["bg"] == "#1E1F22" and len(m["theme"]) == 8, m["theme"])
        c.ok("ページの中で HTML にならない", js(app, "document.querySelectorAll('img').length", tricky) == 0)
        c.ok("安全なコンテキスト", js(app, "window.isSecureContext && location.protocol === 'https:'", tricky) is True)
        app.open(tricky, 0, 0)
        app.type("edited ")
        app.command("preview.open")
        got = wait_until(lambda: js(app, "demo.messages.at(-1).text", tricky).startswith("edited "))
        c.ok("編集すると送り直す (opening ではない)", got and js(app, "demo.messages.at(-1).opening", tricky) is False)
        app.open(tricky, 0, 0)  # WebView にフォーカスがあるうちは app.key を使わない (別プロセスのウィンドウへは送れない)
        app.key("Ctrl+Z")
        app.command("preview.open")
        js(app, "location.reload()", tricky)
        got = wait_until(lambda: js(app, "window.demo && demo.messages.length", tricky) == 1)
        c.ok("ページを読み直すと、また届く", got)

    def scope():
        # 通信を止める引数は、プレビューの WebView の環境 (1 つごとに別のフォルダーと別のプロセス) にだけ付く
        flags = ("--proxy-server=http://127.0.0.1:1", "--webrtc-ip-handling-policy=disable_non_proxied_udp")
        first = browser_processes(app.proc.pid)
        c.ok("プレビューの環境には通信を止める引数がある", first and all(f in line for line in first.values() for f in flags), list(first))
        app.command("browser.toggle")
        wait_until(lambda: len(browser_processes(app.proc.pid)) > len(first), 30, 1)
        added = {k: v for k, v in browser_processes(app.proc.pid).items() if k not in first}
        c.ok("内蔵ブラウザーは別の環境で、引数が付かない", added and not any(f in line for line in added.values() for f in flags), list(added))
        app.command("browser.toggle")

    def sandbox():
        before = tab_for(app.state(), tricky)
        focus(app, tricky)
        app.type("RUN-ATTACK ")
        app.command("preview.open")
        wait_until(lambda: js(app, "!!demo.attacked", tricky), 10)
        time.sleep(4)
        r = js(app, "demo.results", tricky)
        c.ok("自分のファイルは読める", r.get("own") == "own file", r)
        c.ok("ページのフォルダーの外は読めない", str(r.get("up")) in ("403", "404") and r.get("encodedUp") == "403" and r.get("link") == "403", r)
        c.ok("fetch は止まる", r.get("fetch") == "blocked" and r.get("remote") == "blocked" and r.get("ws") == "blocked", r)
        c.ok("埋め込みのスクリプトと eval は動かない", js(app, "[!!window.inlineRan, !!window.evalRan]", tricky) == [False, False])
        v = js(app, "demo.violations", tricky)
        c.ok("CSP が止めたと知らせる", any("connect" in x for x in v) and any("script" in x for x in v) and any("img" in x for x in v), v)
        # ページを出て行こうとする
        for code in (f"location.href='http://{HTTP}/nav'", "location.href='https://evil.invalid/nav'",
                     "location.href='file:///C:/Windows/win.ini'", "location.href='data:text/html,x'",
                     f"(()=>{{const a=document.createElement('a');a.href='http://{HTTP}/a';a.target='_blank';document.body.appendChild(a);a.click()}})()"):
            js(app, code, tricky)
            time.sleep(0.5)
        t = tab_for(app.state(), tricky)
        c.ok("ページは移動しない", t and t["url"].startswith("https://preview.prestoide.invalid/")
             and js(app, "!!window.demo", tricky) is True, t)
        c.ok("手元の受け口に何も届かない (TCP / UDP)", not received, received)
        app.open(tricky, 0, 0)
        app.key("Ctrl+Z")
        app.command("preview.open")
        s = app.state()
        c.ok("形の違うメッセージは捨て、何もしない", t["rejected"] >= before["rejected"] + 9 and len(s["preview"]["tabs"]) >= 1
             and not any(n["id"] == "preview" for n in s["notices"]), (t["rejected"], s["notices"]))

    def problems():
        focus(app, reject)
        app.command("preview.open")
        s = app.wait("知らせとタブの片付け", lambda st: any(n["id"] == "preview" for n in st["notices"]) and not tab_for(st, reject) and st, 25)
        text = next(n["text"] for n in s["notices"] if n["id"] == "preview")
        c.ok("理由を 1 行で知らせる", text == "cannot show this", text)
        open_preview(app, warn)
        focus(app, warn)
        app.type("PLEASE-WARN")
        app.command("preview.open")
        s = app.wait("知らせ", lambda st: any(n["text"] == "first warning" for n in st["notices"]) and st, 10)
        time.sleep(0.5)
        s = app.state()
        c.ok("開いた後の close は聞かない", tab_for(s, warn), s["preview"]["tabs"])
        c.ok("知らせは 1 回の送信につき 1 回", not any(n["text"] == "second warning" for n in s["notices"]), s["notices"])
        app.open(warn, 0, 0)
        app.key("Ctrl+Z")

    def reload_and_remove():
        app.command("plugin.reload")
        time.sleep(0.5)
        c.ok("読み直しても、残っているプレビューのタブはそのまま", tab_for(app.state(), tricky))
        (demo / "page" / "out").rmdir()
        shutil.move(demo, work / "removed")
        app.command("plugin.reload")
        s = app.wait("タブが閉じる", lambda st: not st["preview"]["tabs"] and st, 10)
        focus(app, tricky)
        p = app.state()["preview"]
        bundled = (exe.parent / "plugins").exists()
        c.ok("プラグインが無くなると、メニューから消える", bundled or (not p["inMenu"] and not p["enabled"]), p)
        shutil.move(work / "removed", demo)
        app.command("plugin.reload")
        app.wait("戻る", lambda st: st["preview"]["enabled"] and st, 10)

    c.step("menu", menu)
    c.step("source", source)
    c.step("scope", scope)
    c.step("sandbox", sandbox)
    c.step("problems", problems)
    c.step("reload_and_remove", reload_and_remove)
    # WebView を捨てた後の終了は、混んでいる PC では quit() の ShowWindow が 10 秒以上戻らないことがある
    c.step("閉じる", lambda: app.close(60))

# ---- 制限モード (信頼していないフォルダー)。プラグインは利用者が入れたものなので、プレビューは使える ----
data2 = work / "data2"
shutil.copytree(demo, data2 / "plugins" / "demo")
with App(exe, data2, proj, shots=work, trust=False) as app:
    def restricted():
        app.wait("信頼の確認", lambda st: st["dialog"] and st, 15)
        app.ask("dialog", button=0)
        app.wait("確認が閉じる", lambda st: not st["dialog"], 10)
        open_preview(app, tricky)
        c.ok("制限モードでもプレビューできる", js(app, "demo.messages[0].text", tricky) == TRICKY)

    c.step("restricted", restricted)
    c.step("閉じる (制限モード)", lambda: app.close(10))

tcp.close()
udp.close()
c.finish()
