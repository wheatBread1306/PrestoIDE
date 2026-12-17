"""U26: エージェントワークスペース (worktree 並列タスク、差分タブ、取り込み、指示配布、破棄、MCP 連動)。
python tests/gui/check_u26.py --dir build-dev
"""
import subprocess
import time
from pathlib import Path

from guilib import App, Checker, make_project, setup


def git(cwd: Path, *args: str) -> subprocess.CompletedProcess:
    r = subprocess.run(
        ["git", *args],
        cwd=str(cwd),
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=30,
    )
    if r.returncode != 0:
        raise RuntimeError(f"git {' '.join(args)} failed ({r.returncode}): {r.stderr}\n{r.stdout}")
    return r


def create_agent_task(app: App, name: str):
    """agents.new コマンドから prompt -> baseBranch pick -> tool pick (シェルだけ) を通してタスクを作る。"""
    app.command("agents.new")
    app.wait(f"タスク名入力 ({name})", lambda s: s["dialog"] is not None, 10)
    app.type(name)
    app.key("Enter")

    app.wait(f"ブランチ選択 ({name})", lambda s: s["pick"] and s["pick"]["visible"], 10)
    app.key("Enter")  # 既定 (現在のブランチ)

    app.wait(f"道具選択 ({name})", lambda s: s["pick"] and s["pick"]["visible"], 10)
    app.type("シェルだけ")
    app.wait(f"シェルだけ絞り込み ({name})",
             lambda s: s["pick"] and s["pick"]["visible"] and any("シェルだけ" in v for v in s["pick"]["visible"]),
             5)
    app.key("Enter")

    return app.wait(
        f"タスク作成完了 ({name})",
        lambda s: next((t for t in s["agents"]["tasks"] if t["name"] == name and t["terminalAlive"]), None),
        20,
    )


exe, work = setup("u26")
c = Checker()

# 1) 本物の git リポジトリを持つプロジェクトを用意
proj = make_project(work / "proj")
# make_project が置いた空の .git ファイルを消して本物の git init を行う
dot_git = proj / ".git"
if dot_git.is_file():
    dot_git.unlink()
git(proj, "init", "-b", "main")
git(proj, "config", "user.name", "PrestoTest")
git(proj, "config", "user.email", "test@example.com")
git(proj, "add", "-A")
git(proj, "commit", "-m", "initial commit")

with App(exe, work, proj) as app:
    app.wait("起動完了", lambda s: "agents" in s and s["agents"] is not None, 10)

    # メニューの AI 分類にエージェントコマンドが並ぶこと
    menu = app.ask("menu")
    c.ok("未分類コマンドがない", not menu["unclassified"], menu["unclassified"])
    ai_group = next((item for item in menu["items"] if item["text"] == "AI"), None)
    ai_ids = {ch["id"] for ch in (ai_group["children"] if ai_group else []) if ch["id"]}
    for cid in ("agents.panel", "agents.new", "agents.diff", "agents.merge", "agents.broadcast", "agents.discard"):
        c.ok(f"AI メニューに {cid} がある", cid in ai_ids, sorted(ai_ids))

    # 左バーにエージェントアイコンがあること
    bar_ids = [b["id"] for b in app.state()["bar"]]
    c.ok("左バーに agents アイコンがある", "agents" in bar_ids, bar_ids)

    # 2) agents.new で 1 つ目のタスクを作成 (シェルだけ)
    t1 = create_agent_task(app, "task-a")
    wt1 = Path(t1["worktree"])
    c.ok("worktree フォルダーが作られる", wt1.is_dir(), wt1)
    c.ok("ブランチ名が agent/task-a", t1["branch"] == "agent/task-a", t1)
    c.ok("ターミナルが起動している", t1["terminalAlive"], t1)

    # MCP の workspaceFolders に worktree が含まれること
    ws_folders = [Path(p).resolve() for p in app.state()["ai"]["workspaceFolders"]]
    c.ok("MCP workspaceFolders に worktree が含まれる", wt1.resolve() in ws_folders, ws_folders)

    # シェルがプロンプトを出すのを少し待つ
    app.wait("task-a シェル準備",
             lambda s: any(t["name"] == "task-a" and len(t["terminalTail"].strip()) > 0 for t in s["agents"]["tasks"]),
             10)

    # 3) ターミナルへ send で src/main.cpp を書き換えるコマンドを送る
    app.ask("agents", action="send", name="task-a",
            text="Set-Content -Path 'src/main.cpp' -Value '// modified by agent task-a\nint main() { return 42; }\n'",
            enter=True)
    app.wait("worktree のファイルが書き換わる",
             lambda s: (wt1 / "src/main.cpp").exists() and "modified by agent task-a" in (wt1 / "src/main.cpp").read_text("utf-8"),
             15)
    app.ask("agents", action="refresh")
    t1_diff = app.wait(
        "差分の数が状態に出る",
        lambda s: next((t for t in s["agents"]["tasks"] if t["name"] == "task-a" and t["diffFiles"] >= 1), None),
        15,
    )
    c.ok("差分のファイル数と追加行が検出される", t1_diff["diffFiles"] >= 1 and t1_diff["diffAdded"] >= 1, t1_diff)

    # 4) 「差分を見る」で差分のタブを開く
    app.ask("agents", action="select", name="task-a")
    app.command("agents.diff")
    pick = app.wait("差分ファイル選択", lambda s: s["pick"] and s["pick"]["visible"] and s["pick"], 10)
    c.ok("変更ファイル一覧に src/main.cpp がある", any("main.cpp" in v for v in pick["visible"]), pick["visible"])
    app.key("Enter")
    app.wait("差分タブが開く", lambda s: len(s["agents"]["diffTabs"]) >= 1, 10)
    time.sleep(0.3)
    app.shot("diff")

    # 5) 「取り込む」で未コミット変更をコミットし、元の main ブランチへマージ
    app.ask("agents", action="select", name="task-a")
    app.command("agents.merge")
    dlg_commit = app.wait("コミット確認ダイアログ", lambda s: s["dialog"] and s["dialog"], 10)
    c.ok("未コミット変更のコミット確認が出る", "コミット" in dlg_commit["title"], dlg_commit)
    app.ask("dialog", button=0)  # コミットして取り込む

    app.wait("コミットメッセージ入力",
             lambda s: s["dialog"] and s["dialog"]["title"] == "コミットメッセージ", 10)
    app.key("Enter")  # 既定のメッセージ "<名前> の変更" を使う

    app.wait("マージ完了",
             lambda s: not s["agents"]["busy"] and "modified by agent task-a" in (proj / "src/main.cpp").read_text("utf-8"),
             20)
    log_out = git(proj, "log", "--oneline", "-n", "5").stdout
    c.ok("元のブランチにマージコミットと変更が入った",
         "agent/task-a" in log_out and "task-a" in log_out,
         log_out)

    # 6) 2 つ目のタスクを作成し、「指示を配る」で両方のターミナルに同じ文が届くことを確かめる
    t2 = create_agent_task(app, "task-b")
    wt2 = Path(t2["worktree"])
    c.ok("2 つ目の worktree が作られる", wt2.is_dir(), wt2)
    app.wait("task-b シェル準備",
             lambda s: any(t["name"] == "task-b" and len(t["terminalTail"].strip()) > 0 for t in s["agents"]["tasks"]),
             10)

    app.command("agents.broadcast")
    app.wait("指示入力ダイアログ", lambda s: s["dialog"] is not None, 10)
    app.type("echo BROADCAST_PING_U26")
    app.key("Enter")

    bpick = app.wait("送信先選択", lambda s: s["pick"] and s["pick"]["visible"] and s["pick"], 10)
    c.ok("送信先に「すべての動作中のタスク」がある",
         any("すべての動作中のタスク" in v for v in bpick["visible"]),
         bpick["visible"])
    app.key("Enter")  # 先頭 = すべての動作中のタスク

    def both_received(s):
        by_name = {t["name"]: t for t in s["agents"]["tasks"]}
        return ("task-a" in by_name and "task-b" in by_name
                and "BROADCAST_PING_U26" in by_name["task-a"]["terminalTail"]
                and "BROADCAST_PING_U26" in by_name["task-b"]["terminalTail"])

    app.wait("両方のタスクに指示が届く", both_received, 15)
    c.ok("2 つのタスクのターミナルに同じ文が届いた", True)

    # エージェントパネルの画像を撮る
    time.sleep(0.3)
    app.shot("panel")

    # 7) task-b を「捨てる」で worktree とブランチが消えること
    app.ask("agents", action="select", name="task-b")
    app.command("agents.discard")
    ddlg = app.wait("破棄確認ダイアログ", lambda s: s["dialog"] and s["dialog"], 10)
    c.ok("破棄確認に未コミット数とコミット数が出る",
         "未コミットの変更" in ddlg["detail"] and "コミット数" in ddlg["detail"],
         ddlg)
    app.ask("dialog", button=0)  # 捨てる

    app.wait("task-b が一覧から消える",
             lambda s: all(t["name"] != "task-b" for t in s["agents"]["tasks"]) and not s["agents"]["busy"],
             20)
    c.ok("task-b の worktree が消えた", not wt2.exists(), wt2)
    branches = git(proj, "branch", "--list", "agent/task-b").stdout.strip()
    c.ok("agent/task-b ブランチが消えた", branches == "", branches)

    ws_after = [Path(p).resolve() for p in app.state()["ai"]["workspaceFolders"]]
    c.ok("破棄後 MCP workspaceFolders から task-b が外れた", wt2.resolve() not in ws_after, ws_after)

c.finish()
