"""U10: 右側タブ (SideHost) と WebView2 共通部品。  python tests/gui/check_u10.py --dir build-dev"""
import tempfile
import time
from pathlib import Path

from guilib import App, Checker, make_project, setup

exe, work = setup("u10")
c = Checker()
proj = make_project(work / "proj")
main_cpp = proj / "src/main.cpp"

SAMPLE_HTML = """<!doctype html>
<html>
<head><meta charset="utf-8"><title>WebView Test テスト</title></head>
<body style="background:#1e1f22;color:#dfe1e5;font-family:sans-serif;padding:24px;">
  <h1 id="heading" style="color:#56a8f5;">cpp-editor WebView2</h1>
  <p>右側のタブ切り替えとクリーンアップの確認</p>
</body>
</html>"""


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


def check_tabs_and_webview(app):
    pid = app.proc.pid
    # 起動直後は WebView2 を作っていない
    c.ok("起動時は WebView2 子プロセスなし", not app.children("msedgewebview2.exe"))
    c.ok("起動時は一時フォルダなし", not temp_dirs_for(pid))

    # アセンブリだけを開く (1 つなのでタブ列なし)
    app.open(main_cpp, 0, 0)
    app.key("Alt+2")
    s = app.wait("アセンブリ表示", lambda st: st["side"] == "asm" and st, 10)
    c.ok("1 つならタブ列を出さない", not s["sideHost"]["tabBar"])

    # テスト用 WebView を開く (2 つになるのでタブ列が出る)
    app.ask("web", action="open", side="browser", html=SAMPLE_HTML)
    s = app.wait("WebView 準備完了", lambda st: (st["web"]["ready"] or st["web"]["failed"]) and st, 25)
    c.ok("WebView2 が起動した", s["web"]["ready"], s["web"]["error"])
    c.ok("新しく登録したブラウザが前", s["side"] == "browser")
    c.ok("2 つ以上でタブ列が出る", s["sideHost"]["tabBar"] and len(s["sideHost"]["tabs"]) == 2, s["sideHost"])
    c.ok("一時フォルダが作られた", bool(temp_dirs_for(pid)))

    # タイトルとスクリプト実行
    s = app.wait("タイトル反映", lambda st: st["web"]["title"] == "WebView Test テスト" and st, 10)
    c.ok("タイトルを読める", s["web"]["title"] == "WebView Test テスト", s["web"]["title"])

    res = app.ask("web", action="script", code="document.getElementById('heading').textContent + ':' + (1 + 2)")
    seq = res["seq"]
    s = app.wait("スクリプト完了", lambda st: st["web"]["scriptSeq"] >= seq and st, 10)
    c.ok("スクリプト結果を読める", s["web"]["scriptOk"] and s["web"]["scriptResult"] == '"cpp-editor WebView2:3"',
         s["web"]["scriptResult"])

    # 画像を撮る (PrintWindow の PW_RENDERFULLCONTENT で写るか確認用)
    app.shot("webview_with_tabs")

    # タブ切り替え: アセンブリ ↔ ブラウザ
    app.ask("side", select="asm", focus=False)
    s = app.wait("アセンブリへ切替", lambda st: st["side"] == "asm" and st, 5)
    c.ok("アセンブリタブへ切り替わる", s["side"] == "asm")
    app.shot("asm_with_tabs")

    app.ask("side", select="browser", focus=True)
    s = app.wait("ブラウザへ戻す", lambda st: st["side"] == "browser" and st, 5)
    c.ok("ブラウザタブへ戻る", s["side"] == "browser")
    c.ok("隠れたアセンブリの色が消える", not s["tints"])

    # フォーカスとショートカット経路 (SendInput なし)
    s = app.wait("WebView にフォーカス", lambda st: st["focus"] == "side" and st, 5)
    c.ok("WebView フォーカス時は focus == side", s["focus"] == "side", s["focus"])

    c.ok("Ctrl+C はページへ渡す", not app.ask("web", action="key", chord="Ctrl+C")["handled"])
    c.ok("Ctrl+F はページへ渡す", not app.ask("web", action="key", chord="Ctrl+F")["handled"])
    c.ok("Alt+Left はページへ渡す", not app.ask("web", action="key", chord="Alt+Left")["handled"])

    c.ok("Alt+1 はアプリが横取りする", app.ask("web", action="key", chord="Alt+1")["handled"])
    s = app.wait("Alt+1 でツリーへ", lambda st: st["focus"] == "tree" and st, 5)
    c.ok("横取りしたコマンドが動く", s["focus"] == "tree", s["focus"])

    app.ask("web", action="focus")
    app.wait("WebView へ戻す", lambda st: st["focus"] == "side", 5)
    c.ok("Esc で編集へ戻る", app.ask("web", action="key", chord="Esc")["handled"])
    s = app.wait("編集へ戻る", lambda st: st["focus"] == "editor" and st, 5)
    c.ok("Esc で focus == editor", s["focus"] == "editor", s["focus"])

    # WebView を閉じるとアセンブリに戻り、子プロセスと一時フォルダが消える
    app.ask("web", action="close")
    s = app.wait("閉じてアセンブリへ戻る", lambda st: st["side"] == "asm" and not st["web"]["open"] and st, 5)
    c.ok("閉じた後はタブ列が消える", not s["sideHost"]["tabBar"])
    c.ok("閉じた後に msedgewebview2 子プロセスが残らない",
         wait_until(lambda: not app.children("msedgewebview2.exe"), timeout=10),
         app.children("msedgewebview2.exe"))
    c.ok("閉じた後に一時フォルダが残らない",
         wait_until(lambda: not temp_dirs_for(pid), timeout=10),
         temp_dirs_for(pid))


def check_cleanup_on_app_close():
    with App(exe, work / "data2", proj, shots=work) as app:
        pid = app.proc.pid
        app.ask("web", action="open", side="browser", html=SAMPLE_HTML)
        s = app.wait("終了テスト用 WebView 準備", lambda st: (st["web"]["ready"] or st["web"]["failed"]) and st, 25)
        c.ok("終了テスト用 WebView が起動", s["web"]["ready"], s["web"]["error"])
        c.ok("終了前に一時フォルダあり", bool(temp_dirs_for(pid)))
        code = app.close(timeout=10)
        c.ok("アプリが正常終了した", code == 0, code)
        c.ok("アプリ終了後に一時フォルダが残らない",
             wait_until(lambda: not temp_dirs_for(pid), timeout=5),
             temp_dirs_for(pid))
        c.ok("アプリ終了後に msedgewebview2 子プロセスが残らない",
             wait_until(lambda: not app.children("msedgewebview2.exe"), timeout=5),
             app.children("msedgewebview2.exe"))


with App(exe, work / "data1", proj, shots=work) as app:
    c.step("tabs_and_webview", lambda: check_tabs_and_webview(app))

c.step("cleanup_on_app_close", check_cleanup_on_app_close)
c.finish()
