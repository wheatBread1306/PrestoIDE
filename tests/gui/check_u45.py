"""U45: 同梱プラグイン vtune の Hotspots を、実物の VTune で通す。ビルド → 計測 → 行別の CPU 時間が、エディタの行の背景色になる →
色を消す → 前回の結果から色を付け直す。管理者権限が要らない Hotspots だけを使う。
要るもの: Intel VTune Profiler (oneAPI)。なければ飛ばす。いまのソースの plugin.json とビルドした presto-vtune.exe を data_dir/plugins/vtune に置いて動かす。
計測が終わると VTune の画面が開くので、このテストが始めたあとに起動した vtune の画面とバックエンドは、終わりに閉じる。
python tests/gui/check_u45.py --dir build
"""
import json
import os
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

volatile double sink;

int main() {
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

started = datetime.now()


def close_vtune_started_after_test():
    """このテストの後に起動した vtune の画面・バックエンド・ワーカーだけを閉じる。"""
    since = started.strftime("%Y-%m-%d %H:%M:%S")
    ps = ("Get-CimInstance Win32_Process -Filter \"Name like 'vtune%'\" | Where-Object { $_.CreationDate -gt [datetime]'" + since + "' } "
          "| ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }")
    subprocess.run(["powershell", "-NoProfile", "-Command", ps], capture_output=True)


def bg(s):
    return {b["line"]: b["rgb"] for b in s["backgrounds"]}


try:
    with App(exe, data, arg=str(proj)) as app:
        def build():
            app.open(main_cpp, 0, 0)
            app.wait("構成", lambda s: s["build"]["state"] in ("ready", "failed") and s, 120)
            app.key("Ctrl+F9")
            app.wait("ビルド開始", lambda s: s["build"]["building"] or (s["build"]["last"] and s["build"]["last"]["ok"]), 15)
            s = app.wait("ビルド完了", lambda s: not s["build"]["building"] and s["build"]["last"] and s["build"]["last"]["ok"] and s, 180)
            c.ok("ビルドできる", True, s["build"]["last"])

        def menu():
            ids = [i["id"] for sub in app.ask("menu")["items"] for i in sub.get("children", []) if i.get("id", "").startswith("plugin.vtune.")]
            c.ok("メニューに並ぶ", {"plugin.vtune.hotspots", "plugin.vtune.heat-last", "plugin.vtune.heat-clear", "plugin.vtune.open-last"} <= set(ids), ids)

        def heat():
            app.command("plugin.vtune.hotspots")
            s = app.wait("CPU 時間の色が付く", lambda s: s["backgrounds"] and s, 240)
            got = bg(s)
            c.ok("計測のあと、エディタの行に色が付く", True, got)
            c.ok("一番 CPU 時間が長い行 (ループの中の x += 1.0 / i) が一番濃い", got.get(HOT) is not None and got[HOT] == max(got.values(), key=lambda v: v >> 16), (HOT, got))
            c.ok("色は 10 色以内", len(set(got.values())) <= 10, got)
            c.ok("右端の帯にも出る", s["overview"]["backgrounds"] == len(got), s["overview"])
            app.shot("vtune-heat")

        def clear_and_again():
            app.command("plugin.vtune.heat-clear")
            app.wait("色が消える", lambda s: not s["backgrounds"] and s, 20)
            c.ok("「行の色を消す」で消える", True)
            app.command("plugin.vtune.heat-last")
            s = app.wait("前回の結果から付け直す", lambda s: s["backgrounds"] and s, 120)
            c.ok("「前回の結果を行の色で表示」で付く", bg(s).get(HOT) is not None, bg(s))

        c.step("build", build)
        c.step("menu", menu)
        c.step("heat", heat)
        c.step("clear_and_again", clear_and_again)
        c.step("閉じる", lambda: app.close(10))
finally:
    close_vtune_started_after_test()

c.finish()
