"""U38: 初めて開くフォルダーの信頼の確認。信頼しなければ制限モード (構成も git も動かない)、帯の「信頼する」で開き直す。
python tests/gui/check_u38.py --dir build
"""
import json
import os
import shutil
import signal
import subprocess
import time

from guilib import App, Checker, setup

exe, work = setup("u38")
c = Checker()

proj = work / "app"
proj.mkdir()
(proj / "CMakeLists.txt").write_text(
    "cmake_minimum_required(VERSION 3.20)\nproject(app CXX)\nadd_executable(app main.cpp)\n", "utf-8")
(proj / "main.cpp").write_text("int main() { return 0; }\n", "utf-8")
subprocess.run(["git", "init", "-q"], cwd=proj, check=True)
data = work / "data"


def trusted():
    f = data / "state.json"
    return json.loads(f.read_text("utf-8")).get("trusted", []) if f.exists() else []


def built():
    return any(proj.glob("cmake-build-*"))


def asked(app):
    return app.wait("信頼の確認が出る", lambda s: s["dialog"] and s, 30)


# 信頼しない: 何も動かさず、保存もしない
with App(exe, data, proj, shots=work, trust=False) as app:
    s = asked(app)
    c.ok("確認のウィンドウのボタン", s["dialog"]["buttons"] == ["信頼しない", "信頼して開く"], s["dialog"])
    app.ask("dialog", button=0)
    app.wait("確認が閉じる", lambda st: not st["dialog"], 10)
    time.sleep(4)  # git の最初の更新 (1 秒後) と構成が始まるはずの時間
    s = app.state()
    c.ok("構成しない", not built(), list(proj.iterdir()))
    c.ok("git を読まない", not s["git"].get("branch"), s["git"])
    c.ok("保存しない", not trusted(), trusted())

# 次に開くとまた聞く。信頼すると構成する
with App(exe, data, proj, shots=work, trust=False) as app:
    asked(app)
    app.ask("dialog", button=1)
    app.wait("構成が始まる", lambda st: built(), 60)
    c.ok("信頼を保存", len(trusted()) == 1, trusted())

# 信頼した後は聞かない
with App(exe, data, proj, shots=work, trust=False) as app:
    time.sleep(2)
    c.ok("もう聞かない", not app.state()["dialog"], app.state()["dialog"])

# 帯の「信頼する」: 保存して、ウィンドウを開き直す
data = work / "data-notice"
shutil.rmtree(next(proj.glob("cmake-build-*")))
with App(exe, data, proj, shots=work, trust=False) as app:
    asked(app)
    app.ask("dialog", button=0)
    app.wait("確認が閉じる", lambda st: not st["dialog"], 10)
    app.ask("notice", id="trust", action=0)
    launched = data / "test-launched.json"
    end = time.time() + 30
    while time.time() < end and not launched.exists():
        time.sleep(0.1)
    c.ok("開き直す", launched.exists())
    if launched.exists():
        pid = json.loads(launched.read_text("utf-8"))["pid"]
        try:
            end = time.time() + 60
            while time.time() < end and not built():
                time.sleep(0.2)
            c.ok("開き直したウィンドウは聞かずに構成する", built() and len(trusted()) == 1, trusted())
        finally:
            os.kill(pid, signal.SIGTERM)  # このテストが開かせたウィンドウだけを閉じる

# 上のフォルダーを信頼していても、後から置かれたリポジトリ (.git がある) は聞く。無いフォルダーは聞かない
data = work / "data-parent"
data.mkdir()
(data / "state.json").write_text(json.dumps({"trusted": [str(work.resolve())]}), "utf-8")
plain = work / "plain"
plain.mkdir()
with App(exe, data, plain, shots=work, trust=False) as app:
    time.sleep(2)
    c.ok("信頼したフォルダーの下は聞かない", not app.state()["dialog"], app.state()["dialog"])
with App(exe, data, proj, shots=work, trust=False) as app:
    asked(app)
    app.ask("dialog", button=0)
    app.wait("確認が閉じる", lambda st: not st["dialog"], 10)
    c.ok("信頼したフォルダーの下でも、リポジトリは聞く", trusted() == [str(work.resolve())], trusted())

c.finish()
