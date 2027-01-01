"""U12: Markdown プレビュー (表示、ライブ反映、スクロール保持、XSS 防止、相対画像、リンク、後始末)。
python tests/gui/check_u12.py --dir build-dev
"""
import http.server
import json
import tempfile
import threading
import time
from pathlib import Path

from guilib import App, Checker, make_project, save_png, setup

exe, work = setup("u12")
c = Checker()
proj = make_project(work / "proj")
docs = proj / "docs"
docs.mkdir(parents=True, exist_ok=True)

# 外のネットワークへ出ず、ローカルの相対 PNG 画像を作る (48x48)
png_w, png_h = 48, 48
bgra = bytes([0xF5, 0xA8, 0x56, 0xFF] * (png_w * png_h))
save_png(docs / "dot.png", png_w, png_h, bgra)

paragraphs = "\n\n".join(f"段落 {i}: スクロール保持と位置合わせを確認するための本文テキストです。" for i in range(1, 45))
README_TEXT = f"""# はじめに

| 項目 | 状態 |
|---|---|
| 表 | ~~古い~~ 新しい |

- [x] チェック済み
- [ ] 未完了

![dot](dot.png)

[ソースを開く](../src/main.cpp) / [下のセクション](#下のセクション)

<script>window.__xss = 1;</script>
<img src="missing-xss.png" onerror="window.__xss = 2">
<meta http-equiv="refresh" content="0;url=http://127.0.0.1:9/">

```sh
# コードブロック内のコメントは見出しではない
echo hello
```

{paragraphs}

## 下のセクション

最後の段落です。
"""
readme = docs / "README.md"
readme.write_text(README_TEXT, "utf-8", newline="\n")
main_cpp = proj / "src/main.cpp"


def same(a, b):
    return a is not None and a != "" and Path(a) == Path(b)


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


def run_js(app, code, timeout=10):
    seq = app.ask("markdown", action="script", code=code)["seq"]
    s = app.wait("Markdown スクリプト完了", lambda st: st["markdown"]["scriptSeq"] >= seq and st, timeout)
    return s["markdown"]["scriptOk"], s["markdown"]["scriptResult"]


def check_markdown(app):
    pid = app.proc.pid
    c.ok("起動時は WebView2 子プロセスなし", not app.children("msedgewebview2.exe"))
    c.ok("起動時は一時フォルダなし", not temp_dirs_for(pid))

    # メニューの分類に markdown.preview がある
    m = app.ask("menu")
    c.ok("分類なしのコマンドがない", m["unclassified"] == [], m["unclassified"])
    view_items = next((i.get("children", []) for i in m["items"] if i.get("text") == "表示"), [])
    c.ok("表示メニューに markdown.preview がある", any(ch.get("id") == "markdown.preview" for ch in view_items))

    # .cpp タブではプレビューボタンが出ず、.md タブで出る
    app.open(main_cpp, 0, 0)
    s = app.state()
    c.ok(".cpp ではタブ右端のボタンが出ない", not s["tabActions"], s["tabActions"])

    app.open(readme, 0, 0)
    s = app.state()
    c.ok(".md でタブ右端のプレビューボタンが出る",
         any(a["id"] == "markdown.preview" and a["label"] == "プレビューを横に表示" for a in s["tabActions"]),
         s["tabActions"])

    # プレビューを開く
    app.command("markdown.preview")
    s = app.wait("Markdown プレビュー準備", lambda st: (st["markdown"]["ready"] or st["markdown"]["failed"]) and st, 25)
    c.ok("プレビューが開いて準備完了", s["markdown"]["open"] and s["markdown"]["ready"], s["markdown"])
    c.ok("右側が markdown", s["side"] == "markdown", s["side"])
    c.ok("文書のパスが反映される", same(s["markdown"]["path"], readme), s["markdown"]["path"])
    c.ok("HTML に見出し id が入っている", 'id="はじめに"' in s["markdown"]["html"])

    # 本文が DOM に載るのを待つ
    c.ok("DOM に #md-body が表示される",
         wait_until(lambda: run_js(app, "Boolean(document.getElementById('md-body'))")[1] == "true", timeout=10))

    # 文書中の <script> と onerror が動いていないこと
    ok, res = run_js(app, "typeof window.__xss")
    c.ok("文書中の <script> と onerror が動かない", ok and res == '"undefined"', (ok, res))

    # 相対パスの画像が表示されること (naturalWidth == 48)
    c.ok("相対パスの画像が読める (naturalWidth)",
         wait_until(lambda: run_js(app, "(function(){var i=document.querySelector('img[alt=\"dot\"]');return i?i.naturalWidth:0;})()")[1] == str(png_w),
                    timeout=10))

    time.sleep(1)  # 最初の描画が画面に出るまで
    c.ok("開いただけで外のページへ移動しない", not app.state()["browser"]["open"])
    app.shot("u12_preview")

    # プレビューを下にスクロールしてから、未保存の編集が 200ms 後に反映され、スクロールが保たれること
    seq = app.ask("markdown", action="scroll", y=360)["seq"]
    s = app.wait("プレビューのスクロール", lambda st: st["markdown"]["scriptSeq"] >= seq and st, 5)
    before_y = json.loads(s["markdown"]["scriptResult"])
    c.ok("プレビューをスクロールできた", isinstance(before_y, int) and before_y >= 150, before_y)

    app.open(readme, 0, 2)
    app.type("LIVE_EDIT ")
    s = app.wait("編集がプレビューへ反映", lambda st: "LIVE_EDIT" in st["markdown"]["html"] and st, 5)
    c.ok("保存せずに編集が反映される", "LIVE_EDIT" in s["markdown"]["html"])
    c.ok("DOM にも編集が反映される",
         wait_until(lambda: "LIVE_EDIT" in run_js(app, "document.getElementById('md-body').textContent")[1], timeout=5))
    ok, after_y_raw = run_js(app, "Math.round(window.scrollY)")
    after_y = json.loads(after_y_raw) if ok and after_y_raw else -1
    c.ok("編集後もスクロール位置が保たれる", abs(after_y - before_y) <= 40 and after_y >= 150, (before_y, after_y))

    # 編集側のスクロールに追従する
    app.ask("scroll", line=80)
    s = app.wait("編集のスクロール追従", lambda st: st["markdown"]["scrollY"] != after_y and st, 5)
    c.ok("編集のスクロールにプレビューが追従", s["markdown"]["scrollY"] > after_y, (after_y, s["markdown"]["scrollY"]))

    # 相対ファイルリンクをクリックすると編集のタブで開く (.md 以外のタブになってもプレビューは最後の文書を保つ)
    run_js(app, "(function(){var a=document.querySelector('a[href*=\"main.cpp\"]');if(a)a.click();return Boolean(a);})()")
    s = app.wait("リンク先のファイルが開く", lambda st: same(st["active"], main_cpp) and st, 10)
    c.ok("相対パスのファイルリンクが編集タブで開く", same(s["active"], main_cpp), s["active"])
    c.ok(".md 以外のタブに替わっても最後の文書を保つ", same(s["markdown"]["path"], readme), s["markdown"]["path"])
    app.shot("u12_after_link")

    # .md 文書を閉じるとプレビュータブも自動で閉じ、WebView が破棄される
    app.open(readme, 0, 0)
    app.key("Ctrl+S")
    app.key("Ctrl+F4")
    s = app.wait("文書を閉じたらプレビューも閉じる", lambda st: not st["markdown"]["open"] and st, 5)
    c.ok("文書を閉じたらプレビューも閉じる", not s["markdown"]["open"])
    c.ok("閉じた後に msedgewebview2 子プロセスが残らない",
         wait_until(lambda: not app.children("msedgewebview2.exe"), timeout=10),
         app.children("msedgewebview2.exe"))
    c.ok("閉じた後に一時フォルダが残らない",
         wait_until(lambda: not temp_dirs_for(pid), timeout=10),
         temp_dirs_for(pid))


def check_remote_images():
    # 外へは出ないように、手元のサーバーを「外のサーバー」にする
    hits = []

    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, format, *args):
            pass

        def do_GET(self):
            hits.append(self.path)
            self.send_response(200)
            self.send_header("Content-Type", "image/png")
            self.end_headers()
            self.wfile.write((docs / "dot.png").read_bytes())

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    url = f"http://127.0.0.1:{server.server_address[1]}"
    remote = docs / "remote.md"
    # 中身が帯をまねても、押せるものにはならない
    remote.write_text(f"# 外の画像\n\n![r]({url}/a.png)\n\n![dot](dot.png)\n\n"
                      "![unc](//server.invalid/x.png)\n\n<button onclick=\"x()\">画像を読み込む</button>\n", "utf-8")
    width = lambda alt: run_js(app, f"(function(){{var i=document.querySelector('img[alt=\"{alt}\"]');return i?i.naturalWidth:-1;}})()")[1]
    try:
        app.open(remote, 0, 0)
        app.command("markdown.preview")
        s = app.wait("プレビュー", lambda st: st["markdown"]["ready"] and st, 25)
        c.ok("外の画像があると帯が出る", s["markdown"]["remoteBar"] and not s["markdown"]["remoteAllowed"], s["markdown"])
        c.ok("手元の画像は読む", wait_until(lambda: width("dot") == str(png_w), 10), width("dot"))
        run_js(app, "document.querySelector('button').click()")
        time.sleep(1.5)
        c.ok("押すまで外の画像は読まない", not hits and width("r") == "0", (hits, width("r")))
        app.shot("u12_remote_blocked")
        app.ask("markdown", action="loadImages")
        c.ok("帯を押すと読み込む", wait_until(lambda: width("r") == str(png_w), 10), (hits, width("r")))
        s = app.state()["markdown"]
        c.ok("読み込んだら帯は消える", s["remoteAllowed"] and not s["remoteBar"], s)
        app.open(remote, 0, 2)
        app.type("x")
        time.sleep(1)
        c.ok("編集しても許可は残る", app.state()["markdown"]["remoteAllowed"] and width("r") == str(png_w), width("r"))
        # ほかの文書には及ばない
        other = docs / "remote2.md"
        other.write_text(f"![r]({url}/b.png)\n", "utf-8")
        app.open(other, 0, 0)
        s = app.wait("別の文書", lambda st: same(st["markdown"]["path"], other) and st, 10)
        time.sleep(1.5)
        c.ok("別の文書は読まない", s["markdown"]["remoteBar"] and "/b.png" not in hits, hits)
        # タブを閉じて開き直すと、また聞く
        app.open(remote, 0, 0)
        app.key("Ctrl+S")
        app.key("Ctrl+F4")
        app.open(other, 0, 0)
        app.open(remote, 0, 0)
        if not app.state()["markdown"]["open"]:
            app.command("markdown.preview")
        s = app.wait("開き直し", lambda st: st["markdown"]["ready"] and same(st["markdown"]["path"], remote) and st, 25)
        c.ok("開き直すとまた帯が出る", s["markdown"]["remoteBar"] and not s["markdown"]["remoteAllowed"], s["markdown"])
    finally:
        server.shutdown()


def check_no_auto_open():
    with App(exe, work / "data1", proj, shots=work) as app:
        time.sleep(0.3)
        s = app.state()
        c.ok("次回起動で自動では開かない", not s["markdown"]["open"] and s["side"] != "markdown", s["markdown"])
        c.ok("次回起動で WebView2 子プロセスを作らない", not app.children("msedgewebview2.exe"))
        c.ok("正常終了", app.close(timeout=10) == 0)


with App(exe, work / "data1", proj, shots=work) as app:
    c.step("markdown_preview", lambda: check_markdown(app))
    c.step("remote_images", check_remote_images)
    c.step("close_app", lambda: c.ok("終了", app.close(timeout=10) == 0))

c.step("no_auto_open", check_no_auto_open)
c.finish()
