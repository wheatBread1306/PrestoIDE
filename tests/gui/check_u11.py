"""U11: 組み込みブラウザ (移動・戻る・再読み込み・Cookie 破棄・file: 拒否・Wasm 仮想ホスト・クリーンアップ)。
python tests/gui/check_u11.py --dir build-dev
"""
import http.server
import json
import tempfile
import threading
import time
from pathlib import Path

from guilib import App, Checker, make_project, setup

exe, work = setup("u11")
c = Checker()
proj = make_project(work / "proj")

# add(i32, i32) -> i32 をエクスポートする最小の WebAssembly モジュール (41 バイト)
ADD_WASM = bytes([
    0x00, 0x61, 0x73, 0x6D, 0x01, 0x00, 0x00, 0x00,  # \0asm v1
    0x01, 0x07, 0x01, 0x60, 0x02, 0x7F, 0x7F, 0x01, 0x7F,  # type: (i32, i32) -> i32
    0x03, 0x02, 0x01, 0x00,  # func: type 0
    0x07, 0x07, 0x01, 0x03, 0x61, 0x64, 0x64, 0x00, 0x00,  # export "add" -> func 0
    0x0A, 0x09, 0x01, 0x07, 0x00, 0x20, 0x00, 0x20, 0x01, 0x6A, 0x0B,  # code: local.get 0, local.get 1, i32.add, end
])


def temp_dirs_for(pid):
    base = Path(tempfile.gettempdir()) / "cpp-editor-web"
    if not base.exists():
        return []
    prefix = f"{pid}-"
    return [p for p in base.iterdir() if p.is_dir() and p.name.startswith(prefix)]


def wait_until(cond, timeout=10, interval=0.05):
    end = time.time() + timeout
    while time.time() < end:
        if cond():
            return True
        time.sleep(interval)
    return cond()


def run_script(app, code, timeout=10):
    res = app.ask("browser", action="script", code=code)
    seq = res["seq"]
    s = app.wait("スクリプト完了", lambda st: st["browser"]["scriptSeq"] >= seq and st, timeout)
    return s["browser"]["scriptOk"], s["browser"]["scriptResult"]


class LocalServer:
    def __init__(self):
        self.counter = 0
        outer = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, format, *args):
                pass

            def do_GET(self):
                if self.path == "/page1":
                    body = (
                        "<!doctype html><html><head><meta charset='utf-8'><title>Page One</title></head>"
                        "<body style='background:#1e1f22;color:#dfe1e5;font-family:sans-serif;padding:24px;'>"
                        "<h1 id='h'>Page One</h1>"
                        "<a id='next' href='/page2'>Go to Page Two</a>"
                        "</body></html>"
                    ).encode("utf-8")
                    self.send_response(200)
                    self.send_header("Content-Type", "text/html; charset=utf-8")
                    self.send_header("Cache-Control", "no-store")
                    self.end_headers()
                    self.wfile.write(body)
                elif self.path == "/page2":
                    body = (
                        "<!doctype html><html><head><meta charset='utf-8'><title>Page Two</title></head>"
                        "<body style='background:#1e1f22;color:#dfe1e5;font-family:sans-serif;padding:24px;'>"
                        "<h1 id='h'>Page Two</h1>"
                        "</body></html>"
                    ).encode("utf-8")
                    self.send_response(200)
                    self.send_header("Content-Type", "text/html; charset=utf-8")
                    self.send_header("Cache-Control", "no-store")
                    self.end_headers()
                    self.wfile.write(body)
                elif self.path == "/counter":
                    outer.counter += 1
                    n = outer.counter
                    body = (
                        f"<!doctype html><html><head><meta charset='utf-8'><title>Count {n}</title></head>"
                        f"<body style='background:#1e1f22;color:#dfe1e5;font-family:sans-serif;padding:24px;'>"
                        f"<div id='n'>{n}</div></body></html>"
                    ).encode("utf-8")
                    self.send_response(200)
                    self.send_header("Content-Type", "text/html; charset=utf-8")
                    self.send_header("Cache-Control", "no-store")
                    self.end_headers()
                    self.wfile.write(body)
                else:
                    self.send_response(404)
                    self.end_headers()

        self.httpd = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.port = self.httpd.server_address[1]
        self.base_url = f"http://127.0.0.1:{self.port}"
        self.thread = threading.Thread(target=self.httpd.serve_forever, daemon=True)
        self.thread.start()

    def close(self):
        self.httpd.shutdown()
        self.httpd.server_close()


def prepare_wasm_dir(base):
    parent = base / "wasm_parent"
    sub = parent / "app"
    sub.mkdir(parents=True, exist_ok=True)
    (parent / "secret.txt").write_text("TOP_SECRET", "utf-8")
    (sub / "add.wasm").write_bytes(ADD_WASM)
    html = sub / "index.html"
    html.write_text(
        """<!doctype html>
<html>
<head><meta charset="utf-8"><title>Wasm Test</title></head>
<body style="background:#1e1f22;color:#dfe1e5;font-family:sans-serif;padding:24px;">
  <h1 style="color:#56a8f5;">Wasm Test</h1>
  <pre id="out">running...</pre>
  <script>
    window.__result = null;
    (async () => {
      try {
        const iso = window.crossOriginIsolated === true;
        const { instance } = await WebAssembly.instantiateStreaming(fetch('add.wasm'));
        const sum = instance.exports.add(20, 22);
        const outside = await fetch('/..%2fsecret.txt');
        window.__result = { ok: true, iso, sum, outsideStatus: outside.status };
        document.getElementById('out').textContent = JSON.stringify(window.__result);
      } catch (e) {
        window.__result = { ok: false, error: String(e) };
        document.getElementById('out').textContent = String(e);
      }
    })();
  </script>
</body>
</html>""",
        "utf-8",
    )
    return html


def check_navigation_and_session(app, srv):
    pid = app.proc.pid
    c.ok("起動時はブラウザが閉じている", not app.state()["browser"]["open"])
    c.ok("起動時は WebView2 子プロセスなし", not app.children("msedgewebview2.exe"))

    # ツールバーのボタンで開く
    app.ask("toolbar", id="browser.toggle")
    s = app.wait("ブラウザ準備完了", lambda st: st["browser"]["open"] and (st["browser"]["ready"] or st["browser"]["failed"]) and st, 25)
    c.ok("ブラウザが起動した", s["browser"]["ready"], s["browser"])
    c.ok("右側にブラウザが出ている", s["side"] == "browser", s["side"])

    # 1. 移動
    res = app.ask("browser", action="navigate", url=f"{srv.base_url}/page1")
    c.ok("page1 への移動を受け付け", res.get("accepted"), res)
    s = app.wait("page1 読み込み", lambda st: st["browser"]["title"] == "Page One" and st, 15)
    c.ok("page1 のタイトルと URL", s["browser"]["title"] == "Page One" and s["browser"]["url"].endswith("/page1"), s["browser"])
    app.shot("u11_page1")

    # Cookie を設定する
    ok, _ = run_script(app, "document.cookie = 'session_id=secret123; path=/'; document.cookie")
    c.ok("Cookie を設定できた", ok)
    ok, val = run_script(app, "document.cookie")
    c.ok("Cookie が読める", ok and "session_id=secret123" in val, val)

    # 2. ページ遷移と戻る
    app.ask("browser", action="navigate", url=f"{srv.base_url}/page2")
    s = app.wait("page2 読み込み", lambda st: st["browser"]["title"] == "Page Two" and st["browser"]["canGoBack"] and st, 15)
    c.ok("page2 へ移動して戻れる", s["browser"]["canGoBack"], s["browser"])

    app.ask("browser", action="back")
    s = app.wait("戻る完了", lambda st: st["browser"]["title"] == "Page One" and st, 15)
    c.ok("戻ると page1 に戻る", s["browser"]["url"].endswith("/page1"), s["browser"])

    # 3. 再読み込み
    app.ask("browser", action="navigate", url=f"{srv.base_url}/counter")
    s = app.wait("counter 初回", lambda st: st["browser"]["title"] == "Count 1" and st, 15)
    c.ok("counter 初回は Count 1", s["browser"]["title"] == "Count 1", s["browser"])

    app.command("browser.reload")
    s = app.wait("再読み込み後", lambda st: st["browser"]["title"] == "Count 2" and st, 15)
    c.ok("再読み込みで Count 2 になる", s["browser"]["title"] == "Count 2", s["browser"])

    # 4. file: を拒否
    before_url = s["browser"]["url"]
    res = app.ask("browser", action="navigate", url="file:///C:/Windows/win.ini")
    c.ok("file: の navigate を拒否", res.get("accepted") is False, res)
    time.sleep(0.3)
    c.ok("file: へ移動していない", app.state()["browser"]["url"] == before_url)

    # 5. 閉じて開き直すと Cookie が消える + 一時フォルダと子プロセスが残らない
    app.ask("browser", action="close")
    s = app.wait("ブラウザを閉じる", lambda st: not st["browser"]["open"] and st, 5)
    c.ok("閉じた後は open == False", not s["browser"]["open"])
    c.ok("閉じた後に msedgewebview2 子プロセスが残らない",
         wait_until(lambda: not app.children("msedgewebview2.exe"), timeout=10),
         app.children("msedgewebview2.exe"))
    c.ok("閉じた後に一時フォルダが残らない",
         wait_until(lambda: not temp_dirs_for(pid), timeout=10),
         temp_dirs_for(pid))

    # 開き直して Cookie が消えているか確認
    app.ask("browser", action="navigate", url=f"{srv.base_url}/page1")
    s = app.wait("開き直し後 page1", lambda st: st["browser"]["ready"] and st["browser"]["title"] == "Page One" and st, 25)
    ok, val = run_script(app, "document.cookie")
    c.ok("閉じて開き直すと Cookie が消えている", ok and json.loads(val) == "", val)


def check_wasm_virtual_host(app, wasm_html):
    pid = app.proc.pid
    app.ask("browser", action="openHtml", path=str(wasm_html))
    s = app.wait("Wasm ページ読み込み", lambda st: st["browser"]["ready"] and st["browser"]["title"] == "Wasm Test" and st, 25)
    c.ok("仮のホストで開いた", s["browser"]["url"].startswith("https://app.prestoide.invalid/"), s["browser"])

    def wasm_done():
        ok, res = run_script(app, "window.__result")
        if not ok or res == "null":
            return None
        return json.loads(res)

    result = None
    end = time.time() + 15
    while time.time() < end:
        result = wasm_done()
        if result is not None:
            break
        time.sleep(0.1)

    c.ok("Wasm 実行が完了した", result is not None and result.get("ok") is True, result)
    c.ok("crossOriginIsolated が true", result is not None and result.get("iso") is True, result)
    c.ok("WebAssembly.instantiateStreaming で add(20, 22) == 42", result is not None and result.get("sum") == 42, result)
    c.ok("フォルダの外は 403", result is not None and result.get("outsideStatus") == 403, result)
    app.shot("u11_wasm")

    # 閉じて掃除を確認
    app.ask("browser", action="close")
    app.wait("Wasm 後に閉じる", lambda st: not st["browser"]["open"], 5)
    c.ok("Wasm 後に msedgewebview2 子プロセスが残らない",
         wait_until(lambda: not app.children("msedgewebview2.exe"), timeout=10),
         app.children("msedgewebview2.exe"))
    c.ok("Wasm 後に一時フォルダが残らない",
         wait_until(lambda: not temp_dirs_for(pid), timeout=10),
         temp_dirs_for(pid))


srv = LocalServer()
wasm_html = prepare_wasm_dir(work)
try:
    with App(exe, work / "data", proj, shots=work) as app:
        c.step("navigation_and_session", lambda: check_navigation_and_session(app, srv))
        c.step("wasm_virtual_host", lambda: check_wasm_virtual_host(app, wasm_html))
        app.close()
finally:
    srv.close()

c.finish()
