"""U45: 同梱プラグイン vtune の Hotspots を、実物の VTune で通す。ビルド → 計測 → 行別の CPU 時間が、エディタの行の背景色になる →
色を消す → 前回の結果から色を付け直す。管理者権限が要らない Hotspots だけを使う。
要るもの: Intel VTune Profiler (oneAPI)。なければ飛ばす。いまのソースの plugin.json とビルドした presto-vtune.exe を data_dir/plugins/vtune に置いて動かす。
計測が終わると VTune の画面が開くので、このテストが始めたあとに起動した vtune の画面とバックエンドは、終わりに閉じる。
python tests/gui/check_u45.py --dir build
"""
import base64
import json
import os
import socket
import struct
import urllib.request
import shutil
import subprocess
import sys
import time
from datetime import datetime
from pathlib import Path

from guilib import ROOT, App, Checker, line_of, make_project, setup

exe, work = setup("u45")
c = Checker()

if not any((Path(os.environ.get(v, "")) / "vtune" / "latest" / "bin64" / "vtune.exe").exists()
           for v in ("ONEAPI_ROOT",)) and not any(
        (Path(os.environ.get(v, "")) / "Intel" / "oneAPI" / "vtune" / "latest" / "bin64" / "vtune.exe").exists()
        for v in ("ProgramFiles(x86)", "ProgramFiles")):
    print("飛ばす: Intel VTune Profiler がない")
    sys.exit(0)

BUSY = """\
#include <chrono>
#include <thread>

volatile double sink;

int main() {
    std::thread sleeper([] { std::this_thread::sleep_for(std::chrono::milliseconds(400)); });
    sleeper.join();  // 待ち時間 (Threading の結果に Wait Time が出る)
    const auto start = std::chrono::steady_clock::now();
    double x = 0;
    while (std::chrono::steady_clock::now() - start < std::chrono::seconds(3)) {
        for (int i = 1; i < 20000; ++i) {
            x += 1.0 / i;
        }
        sink = x;
    }
    return 0;
}
"""

proj = make_project(work / "proj")
main_cpp = proj / "src/main.cpp"
main_cpp.write_text(BUSY, "utf-8", newline="\n")
HOT = line_of(BUSY, "x += 1.0 / i")

data = work / "data"
plugin = data / "plugins" / "vtune"
# 同梱の置き場 (ビルド先の plugins/vtune はパッケージ作成のときの古い写しのことがある) より、利用者の置き場が優先される。
# 試すのは、いまのソースの plugin.json と、いまビルドした presto-vtune.exe
(plugin / "bin").mkdir(parents=True)
shutil.copy2(ROOT / "plugins/vtune/plugin.json", plugin / "plugin.json")
shutil.copy2(exe.parent / "presto-vtune.exe", plugin / "bin/presto-vtune.exe")
shutil.copytree(ROOT / "plugins/vtune/web", plugin / "web")

started = datetime.now()


def close_vtune_started_after_test():
    """このテストの後に起動した vtune の画面・バックエンド・ワーカーだけを閉じる。"""
    since = started.strftime("%Y-%m-%d %H:%M:%S")
    ps = ("Get-CimInstance Win32_Process -Filter \"Name like 'vtune%'\" | Where-Object { $_.CreationDate -gt [datetime]'" + since + "' } "
          "| ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }")
    subprocess.run(["powershell", "-NoProfile", "-Command", ps], capture_output=True)


CDP_PORT = 9341


class Page:
    """結果画面 (WebView2) を、リモートデバッグ (CDP) で操作する。WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS でポートを開けておく。"""

    def __init__(self):
        deadline = time.time() + 30
        target = None
        targets = []
        while time.time() < deadline and not target:
            try:
                targets = json.load(urllib.request.urlopen(f"http://127.0.0.1:{CDP_PORT}/json", timeout=2))
                target = next((t for t in targets if t.get("type") == "page" and "vtune.plugin" in t.get("url", "")), None)
            except OSError:
                pass
            if not target:
                time.sleep(0.5)
        if not target:
            raise RuntimeError("結果画面のページが見つからない: " + json.dumps([(t.get("type"), t.get("url")) for t in targets], ensure_ascii=False))
        path = "/" + target["webSocketDebuggerUrl"].split("/", 3)[3]
        self.sock = socket.create_connection(("127.0.0.1", CDP_PORT), timeout=10)
        key = base64.b64encode(os.urandom(16)).decode()
        self.sock.sendall((f"GET {path} HTTP/1.1\r\nHost: 127.0.0.1:{CDP_PORT}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                           f"Sec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n").encode())
        head = b""
        while b"\r\n\r\n" not in head:
            head += self.sock.recv(1)
        self.next_id = 0

    def _recv(self, n):
        buf = b""
        while len(buf) < n:
            part = self.sock.recv(n - len(buf))
            if not part:
                raise RuntimeError("CDP が切れた")
            buf += part
        return buf

    def _frame(self):
        b1, b2 = self._recv(2)
        n = b2 & 0x7F
        if n == 126:
            n = struct.unpack("!H", self._recv(2))[0]
        elif n == 127:
            n = struct.unpack("!Q", self._recv(8))[0]
        return self._recv(n)

    def eval(self, expression):
        self.next_id += 1
        payload = json.dumps({"id": self.next_id, "method": "Runtime.evaluate", "params": {"expression": expression, "returnByValue": True}}).encode()
        mask = os.urandom(4)
        header = bytearray([0x81])
        n = len(payload)
        header += bytes([0x80 | n]) if n < 126 else bytes([0x80 | 126]) + struct.pack("!H", n)
        self.sock.sendall(bytes(header) + mask + bytes(b ^ mask[i % 4] for i, b in enumerate(payload)))
        while True:
            m = json.loads(self._frame())
            if m.get("id") == self.next_id:
                return m["result"]["result"].get("value")

    def close(self):
        self.sock.close()


def vtune_gui_started():
    """このテストが始まったあとに起動した vtune-gui の数。"""
    since = started.strftime("%Y-%m-%d %H:%M:%S")
    ps = ("(Get-CimInstance Win32_Process -Filter \"Name='vtune-gui.exe'\" | Where-Object { $_.CreationDate -gt [datetime]'" + since + "' } | Measure-Object).Count")
    out = subprocess.run(["powershell", "-NoProfile", "-Command", ps], capture_output=True, text=True).stdout.strip()
    return int(out or 0)


def bg(s):
    return {b["line"]: b["rgb"] for b in s["backgrounds"]}


try:
    with App(exe, data, arg=str(proj), extra_env={"WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS": f"--remote-debugging-port={CDP_PORT}",
                                                                 "PRESTOIDE_VTUNE_WEBVIEW_DATA": str(work / "webview-data")}) as app:
        def build():
            app.open(main_cpp, 0, 0)
            app.wait("構成", lambda s: s["build"]["state"] in ("ready", "failed") and s, 120)
            app.key("Ctrl+F9")
            app.wait("ビルド開始", lambda s: s["build"]["building"] or (s["build"]["last"] and s["build"]["last"]["ok"]), 15)
            s = app.wait("ビルド完了", lambda s: not s["build"]["building"] and s["build"]["last"] and s["build"]["last"]["ok"] and s, 180)
            c.ok("ビルドできる", True, s["build"]["last"])

        def menu():
            ids = [i["id"] for sub in app.ask("menu")["items"] for i in sub.get("children", []) if i.get("id", "").startswith("plugin.vtune.")]
            want = {"plugin.vtune." + n for n in ["performance-snapshot", "hotspots", "anomaly-detection", "threading", "uarch-exploration", "memory-access",
                                                    "hpc-performance", "xpu-offload", "gpu-hotspots", "tsx-exploration", "tsx-hotspots", "sgx-hotspots",
                                                    "heat-last", "heat-clear", "open-last"]}
            c.ok("メニューに、VTune の解析がすべて並ぶ", want <= set(ids), sorted(want - set(ids)))

        def heat():
            app.command("plugin.vtune.hotspots")
            s = app.wait("CPU 時間の色が付く", lambda s: s["backgrounds"] and s, 240)
            got = bg(s)
            c.ok("計測のあと、エディタの行に色が付く", True, got)
            c.ok("一番 CPU 時間が長い行 (ループの中の x += 1.0 / i) が一番濃い", got.get(HOT) is not None and got[HOT] == max(got.values(), key=lambda v: v >> 16), (HOT, got))
            c.ok("色は 10 色以内", len(set(got.values())) <= 10, got)
            c.ok("右端の帯にも出る", s["overview"]["backgrounds"] == len(got), s["overview"])
            time.sleep(3)  # 結果画面 (WebView2) が描かれるのを待つ
            app.shot("vtune-heat")

        def result_screen():
            page = Page()
            try:
                def ev(js):
                    return page.eval(js)

                deadline = time.time() + 20
                while time.time() < deadline and not ev("document.querySelectorAll('tr.fn').length"):
                    time.sleep(0.5)
                names = ev("[...document.querySelectorAll('tr.fn td.name')].map(e => e.textContent.replace('▶',''))") or []
                c.ok("関数が並ぶ (ループのある main がある)", "main" in names, names)
                c.ok("タイトルに計測した対象が出る", ev("document.querySelector('.title h1').textContent") == "hello")
                c.ok("全体の CPU 時間が出る", "CPU 時間" in (ev("document.querySelector('.title .sub').textContent") or ""))
                c.ok("全体の内訳が出る", "プロジェクト内" in (ev("document.querySelector('.split').textContent") or ""))
                c.ok("一番長い関数が先頭 (CPU 時間の長い順)", names and names[0] == "main", names[:3])

                # 関数を開くと、その中の重い行が出る
                ev("[...document.querySelectorAll('tr.fn')].find(r => r.querySelector('td.name').textContent.includes('main')).click()")
                time.sleep(0.5)
                c.ok("関数を開くと、重い行が出る", "x += 1.0 / i" in (ev("[...document.querySelectorAll('tr.ln td.name')].map(e => e.textContent).join('\\n')") or ""))

                # 行をクリックすると、エディタでその行が開く
                app.ask("caret", line=0, col=0)
                app.wait("カーソルを先頭へ", lambda s: s["caret"]["line"] == 0 and s, 10)
                ev("[...document.querySelectorAll('tr.ln')].find(r => r.textContent.includes('x += 1.0 / i')).click()")
                s = app.wait("クリックした行へ飛ぶ", lambda s: s["caret"]["line"] == HOT and s, 15)
                c.ok("結果画面の行をクリックすると、エディタでその行が開く", s["caret"]["line"] == HOT, s["caret"])

                # 「一番重い行」のリンクでも開く
                app.ask("caret", line=0, col=0)
                app.wait("カーソルを先頭へ", lambda s: s["caret"]["line"] == 0 and s, 10)
                ev("document.querySelector('tr.fn td.where a').click()")
                s = app.wait("リンクで飛ぶ", lambda s: s["caret"]["line"] == HOT and s, 15)
                c.ok("「一番重い行」のリンクでエディタのその行が開く", s["caret"]["line"] == HOT, s["caret"])

                # 見出しをクリックすると並べ替わる (関数名の昇順)
                ev("[...document.querySelectorAll('thead th')].find(t => t.textContent.startsWith('関数')).click()")
                time.sleep(0.3)
                sorted_names = ev("[...document.querySelectorAll('tr.fn td.name')].map(e => e.textContent.replace('▶',''))") or []
                c.ok("見出しのクリックで並べ替わる", sorted_names == sorted(sorted_names) and sorted_names != names or len(names) < 2, sorted_names[:4])

                # VTune の画面は、押したときだけ開く
                c.ok("Hotspots のあと、VTune の画面は勝手には開かない", vtune_gui_started() == 0, vtune_gui_started())
                ev("[...document.querySelectorAll('.tools .btn')].find(b => b.textContent.includes('VTune')).click()")
                deadline = time.time() + 30
                while time.time() < deadline and vtune_gui_started() == 0:
                    time.sleep(1)
                c.ok("「VTune で開く」を押すと VTune の画面が開く", vtune_gui_started() > 0)
                close_vtune_started_after_test()  # 開いたままにしない (結果のデータを掴んだままになる)
            finally:
                page.close()

        def clear_and_again():
            app.command("plugin.vtune.heat-clear")
            app.wait("色が消える", lambda s: not s["backgrounds"] and s, 20)
            c.ok("「行の色を消す」で消える", True)
            app.command("plugin.vtune.heat-last")
            s = app.wait("前回の結果から付け直す", lambda s: s["backgrounds"] and s, 120)
            c.ok("「前回の結果を行の色で表示」で付く", bg(s).get(HOT) is not None, bg(s))

        def wait_page(analysis, timeout=240):
            """analysis の結果がページに出るまで待ち、そのページを返す。"""
            page = Page()
            deadline = time.time() + timeout
            while time.time() < deadline:
                if analysis in (page.eval("(document.querySelector('.title .sub') || {}).textContent") or ""):
                    return page
                time.sleep(1)
            page.close()
            raise AssertionError(f"{analysis} の結果が出ない")

        def threading_screen():
            app.command("plugin.vtune.threading")
            page = wait_page("Threading")
            try:
                time.sleep(1)
                heads = page.eval("[...document.querySelectorAll('thead th')].map(t => t.textContent).join(',')") or ""
                c.ok("Threading: 関数の表に待ち時間の列が出る", "待ち時間" in heads, heads)
                c.ok("Threading: 関数が並ぶ", (page.eval("document.querySelectorAll('tr.fn').length") or 0) > 0)
                page.eval("[...document.querySelectorAll('.tab')].find(b => b.textContent === '概要').click()")
                time.sleep(0.5)
                text = page.eval("(document.querySelector('.summary') || {}).textContent") or ""
                c.ok("Threading: 概要タブに VTune の概要が出る", "Elapsed Time" in text and "Effective CPU Utilization" in text, text[:120])
                c.ok("Threading: 概要タブでは関数の表を隠す", page.eval("document.querySelectorAll('tr.fn').length") == 0)
                app.shot("vtune-threading-summary")
            finally:
                page.close()

        def snapshot_screen():
            app.command("plugin.vtune.performance-snapshot")
            page = wait_page("Performance Snapshot")
            try:
                time.sleep(1)
                text = page.eval("(document.querySelector('.summary') || {}).textContent") or ""
                c.ok("Performance Snapshot: 概要が出る", "Elapsed Time" in text and "Total Thread Count" in text, text[:120])
                c.ok("Performance Snapshot: 関数の表もタブもない (取れないものは出さない)",
                     page.eval("document.querySelectorAll('table, .tabs').length") == 0)
                c.ok("Performance Snapshot: 実行環境の情報は畳んである", page.eval("(document.querySelector('details.sec') || {}).open") is False)
                c.ok("Performance Snapshot: 「VTune で開く」がある", bool(page.eval("[...document.querySelectorAll('.tools .btn')].some(b => b.textContent.includes('VTune'))")))
                app.shot("vtune-snapshot")
            finally:
                page.close()

        c.step("build", build)
        c.step("menu", menu)
        c.step("heat", heat)
        c.step("result_screen", result_screen)
        c.step("clear_and_again", clear_and_again)
        c.step("threading_screen", threading_screen)
        c.step("snapshot_screen", snapshot_screen)
        c.step("閉じる", lambda: app.close(10))
finally:
    close_vtune_started_after_test()

c.finish()
