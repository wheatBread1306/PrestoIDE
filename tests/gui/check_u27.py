"""U27: 会話の履歴からの分岐 (SessionAdapter、worktree コピー、親子ツリー表示、resume 送信)。
python tests/gui/check_u27.py --dir build-dev
"""
import json
import re
import subprocess
import time
from pathlib import Path

from guilib import App, Checker, ROOT, make_project, setup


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


def claude_folder_name(p: Path) -> str:
    s = str(p.resolve())
    return re.sub(r"[^A-Za-z0-9]", "-", s)


def create_shell_task(app: App, name: str):
    app.command("agents.new")
    app.wait(f"タスク名入力 ({name})", lambda s: s["dialog"] is not None, 10)
    app.type(name)
    app.key("Enter")

    app.wait(f"ブランチ選択 ({name})", lambda s: s["pick"] and s["pick"]["visible"], 10)
    app.key("Enter")

    app.wait(f"道具選択 ({name})", lambda s: s["pick"] and s["pick"]["visible"], 10)
    app.type("シェルだけ")
    app.wait(
        f"シェルだけ絞り込み ({name})",
        lambda s: s["pick"] and s["pick"]["visible"] and any("シェルだけ" in v for v in s["pick"]["visible"]),
        5,
    )
    app.key("Enter")

    return app.wait(
        f"タスク作成完了 ({name})",
        lambda s: next((t for t in s["agents"]["tasks"] if t["name"] == name and t["terminalAlive"]), None),
        20,
    )


exe, work = setup("u27")
c = Checker()

# 1) 本物の git リポジトリを持つプロジェクトを用意
proj = make_project(work / "proj")
dot_git = proj / ".git"
if dot_git.is_file():
    dot_git.unlink()
git(proj, "init", "-b", "main")
git(proj, "config", "user.name", "PrestoTest")
git(proj, "config", "user.email", "test@example.com")
git(proj, "add", "-A")
git(proj, "commit", "-m", "initial commit")

sample_jsonl = ROOT / "tests" / "data" / "sessions" / "sample-session.jsonl"
sample_bytes = sample_jsonl.read_bytes()

with App(exe, work, proj) as app:
    app.wait("起動完了", lambda s: "agents" in s and s["agents"] is not None, 10)

    # AI メニューに agents.history があること
    menu = app.ask("menu")
    c.ok("未分類コマンドがない", not menu["unclassified"], menu["unclassified"])
    ai_group = next((item for item in menu["items"] if item["text"] == "AI"), None)
    ai_by_id = {ch["id"]: ch for ch in (ai_group["children"] if ai_group else []) if ch["id"]}
    c.ok("AI メニューに agents.history がある", "agents.history" in ai_by_id, sorted(ai_by_id))

    # 2) 「シェルだけ」のタスクを作る
    t1 = create_shell_task(app, "task-a")
    wt1 = Path(t1["worktree"])
    c.ok("親タスクの worktree が作られる", wt1.is_dir(), wt1)

    # アダプターのない道具 (shell) では agents.history が無効であること
    menu_shell = app.ask("menu")
    ai_shell = next((item for item in menu_shell["items"] if item["text"] == "AI"), None)
    hist_shell = next((ch for ch in ai_shell["children"] if ch["id"] == "agents.history"), None)
    c.ok("未対応の道具では agents.history が無効 (灰色)", hist_shell is not None and not hist_shell["enabled"], hist_shell)

    # 3) テスト口で dryRunResume を有効化し、task-a の道具を claude に切り替え
    app.ask("agents", action="setDryRunResume", enabled=True)
    app.ask("agents", action="setTool", name="task-a", toolId="claude", toolName="Claude Code")

    menu_claude = app.ask("menu")
    ai_claude = next((item for item in menu_claude["items"] if item["text"] == "AI"), None)
    hist_claude = next((ch for ch in ai_claude["children"] if ch["id"] == "agents.history"), None)
    c.ok("claude に切り替えると agents.history が有効になる", hist_claude is not None and hist_claude["enabled"], hist_claude)

    # 元の worktree に未コミットの変更を作る (分岐先に引き継がれ、元は変わらないことを確かめる)
    main_cpp = wt1 / "src" / "main.cpp"
    uncommitted_text = "// uncommitted edit in parent task-a\nint main() { return 7; }\n"
    main_cpp.write_text(uncommitted_text, encoding="utf-8")

    # 4) CLAUDE_CONFIG_DIR (work/claude-config) に見本の会話を配置
    src_sid = "11111111-1111-4111-8111-111111111111"
    src_session_dir = work / "claude-config" / "projects" / claude_folder_name(wt1)
    src_session_dir.mkdir(parents=True, exist_ok=True)
    src_session_file = src_session_dir / f"{src_sid}.jsonl"
    src_session_file.write_bytes(sample_bytes)

    # 5) 「会話の履歴…」-> 発言一覧 -> 先頭 (最新: CHERRY) を選んで「ここから分岐」
    app.ask("agents", action="select", name="task-a")
    app.command("agents.history")

    pick = app.wait(
        "発言一覧のピッカーが開く",
        lambda s: s["pick"] and s["pick"]["visible"] and s["pick"],
        10,
    )
    visible = pick["visible"]
    c.ok("発言一覧に CHERRY / BANANA / APPLE が出る (新しい順)",
         len(visible) == 3 and "CHERRY" in visible[0] and "BANANA" in visible[1] and "APPLE" in visible[2],
         visible)
    c.ok("取り消した枝の発言は出ない", all("取り消した" not in v for v in visible), visible)

    # 先頭 (CHERRY) を選ぶ -> 名前入力ダイアログが出る
    app.key("Enter")
    dlg = app.wait("分岐タスク名ダイアログ", lambda s: s["dialog"] is not None and s["dialog"], 10)
    c.ok("分岐タスク名ダイアログが出る", "分岐" in dlg["title"], dlg)
    # 既定名 (<元の名前>-fork-1) のまま確定
    app.key("Enter")

    # 6) 子タスクが作成され、ターミナルが立ち上がるのを待つ
    child = app.wait(
        "子タスク作成完了",
        lambda s: next(
            (t for t in s["agents"]["tasks"] if t["parentName"] == "task-a" and t["terminalAlive"]),
            None,
        ),
        25,
    )
    app.wait("分岐処理完了", lambda s: not s["agents"]["busy"], 15)

    wt_child = Path(child["worktree"])
    new_sid = child["sessionId"]
    expected_resume = f"claude --resume {new_sid}"

    c.ok("子のタスク名が task-a-fork-1", child["name"] == "task-a-fork-1", child)
    c.ok("子のブランチ名が agent/task-a-fork-1", child["branch"] == "agent/task-a-fork-1", child)
    c.ok("子の worktree フォルダーが作られる", wt_child.is_dir(), wt_child)
    c.ok("子の worktree に親の未コミット変更が写っている",
         (wt_child / "src" / "main.cpp").read_text("utf-8") == uncommitted_text,
         (wt_child / "src" / "main.cpp").read_text("utf-8"))
    c.ok("親の worktree は変わっていない", main_cpp.read_text("utf-8") == uncommitted_text)

    branches = git(proj, "branch", "--list", child["branch"]).stdout.strip()
    c.ok("git ブランチが作られている", child["branch"] in branches, branches)

    # 新しい会話ファイルが新しい worktree のフォルダー名の下に作られていること
    dst_session_file = work / "claude-config" / "projects" / claude_folder_name(wt_child) / f"{new_sid}.jsonl"
    c.ok("分岐先の会話ファイルが作られている", dst_session_file.is_file(), dst_session_file)
    c.ok("元の会話ファイルが変わっていない", src_session_file.read_bytes() == sample_bytes)

    dst_objs = [json.loads(line) for line in dst_session_file.read_text("utf-8").splitlines() if line.strip()]
    dst_uuids = {o["uuid"] for o in dst_objs if "uuid" in o}
    c.ok("分岐先には u-1 と u-2 が残り u-3 は落ちている",
         "u-1" in dst_uuids and "u-2" in dst_uuids and "u-3" not in dst_uuids,
         sorted(dst_uuids))
    c.ok("分岐先の cwd が新しい worktree に書き換わっている",
         all(Path(o["cwd"]).resolve() == wt_child.resolve() for o in dst_objs if "cwd" in o))

    # ターミナルに claude --resume <id> が送られること
    c.ok("lastResumeCommand が claude --resume <id>",
         app.state()["agents"]["lastResumeCommand"] == expected_resume,
         app.state()["agents"]["lastResumeCommand"])
    app.wait(
        "ターミナルに claude --resume <id> が送られる",
        lambda s: any(
            t["name"] == child["name"] and expected_resume in t["terminalTail"]
            for t in s["agents"]["tasks"]
        ),
        20,
    )
    c.ok("子のターミナルに claude --resume <id> が届いた", True)

    # 一覧の木構造 (親 depth=0 の直下に子 depth=1)
    rows = app.state()["agents"]["rows"]
    c.ok("一覧が親子ツリー順になっている",
         len(rows) == 2 and rows[0]["name"] == "task-a" and rows[0]["depth"] == 0
         and rows[1]["name"] == "task-a-fork-1" and rows[1]["depth"] == 1,
         rows)

    time.sleep(0.3)
    app.shot("panel")

c.finish()
