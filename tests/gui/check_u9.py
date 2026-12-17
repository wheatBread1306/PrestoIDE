"""U9: 同じ文字列のハイライト、目印の帯 (Git 差分)、ファイル種別アイコンと色。
python tests/gui/check_u9.py --dir build-dev
"""
import json
import os
import subprocess

from guilib import App, Checker, line_of, make_project, setup

exe, work = setup("u9")
c = Checker()
proj = make_project(work / "proj")
git_env = dict(GIT_CONFIG_GLOBAL="NUL", GIT_CONFIG_NOSYSTEM="1", GIT_AUTHOR_NAME="t", GIT_AUTHOR_EMAIL="t@example.invalid",
               GIT_COMMITTER_NAME="t", GIT_COMMITTER_EMAIL="t@example.invalid")


def git(*args):
    return subprocess.run(["git", "-c", "core.quotepath=off", *args], cwd=proj, env=dict(os.environ, **git_env),
                          capture_output=True, check=True).stdout.decode("utf-8")


# 種類のアイコンを見比べやすいよう、いくつかファイルを置く
(proj / "README.md").write_text("# Hello\n", "utf-8")
(proj / "data.json").write_text('{"ok": true}\n', "utf-8")
(proj / "script.py").write_text("print('hi')\n", "utf-8")
(proj / ".gitignore").write_text("build/\n", "utf-8")

git("init", "-b", "main")
git("add", "-A")
git("commit", "-m", "first")

# src/main.cpp に変更・追加・削除を入れる
main = proj / "src/main.cpp"
orig = main.read_text("utf-8")
edited = (orig
          .replace("int sum = 0;", "int sum = 1;")
          .replace("    return sum;\n", "    sum += 10;\n    return sum;\n")
          .replace('#include <vector>\n', ''))
main.write_text(edited, "utf-8", newline="\n")

# 未追跡ファイル (帯に Git 差分が出ないことの確認用)
untracked = proj / "src/untracked.cpp"
untracked.write_text("int fresh() { return 42; }\n", "utf-8", newline="\n")


def occurrences(app):
    app.open(main, line_of(edited, "int sum = 1;"), 8)
    # 単語 "sum" を選ぶ (文書内に 4 か所 → ほかの一致は 3 件)
    app.command("edit.expand")
    s = app.wait("単語一致", lambda s: s["occurrences"] == 3 and s, 5)
    c.ok("単語一致の件数", s["occurrences"] == 3, s["occurrences"])
    c.ok("帯の一致", s["overview"]["occurrences"] >= 3, s["overview"])
    app.shot("u9_occurrences")

    # 選択を外すと消える
    app.key("Right")
    s = app.wait("選択解除で消える", lambda s: s["occurrences"] == 0 and s, 5)
    c.ok("選択解除で消える", s["occurrences"] == 0)

    # 部分選択 "su" ("sum" x4 + "result" x2 → ほかの一致は 5 件)
    app.open(main, line_of(edited, "int sum = 1;"), 8)
    app.key("Shift+Right")
    app.key("Shift+Right")
    s = app.wait("部分一致", lambda s: s["occurrences"] == 5 and s, 5)
    c.ok("部分一致の件数", s["occurrences"] == 5, s["occurrences"])

    # 空白だけを選んでもハイライトしない
    app.open(main, line_of(edited, "int sum = 1;"), 0)
    app.key("Shift+Right")
    app.key("Shift+Right")
    s = app.wait("空白は対象外", lambda s: s["occurrences"] == 0 and s, 5)
    c.ok("空白は対象外", s["occurrences"] == 0)


def overview_git(app):
    app.open(main, 0, 0)
    s = app.wait("帯の Git 差分", lambda s: s["overview"]["added"] > 0 and s["overview"]["modified"] > 0 and s["overview"]["deleted"] > 0 and s, 15)
    c.ok("帯の Git 差分", s["overview"]["added"] == 1 and s["overview"]["modified"] == 1 and s["overview"]["deleted"] == 1, s["overview"])
    app.shot("u9_overview")

    # 未追跡のファイルには Git 差分を出さない
    app.open(untracked, 0, 0)
    app.wait("未追跡を開く", lambda s: s["active"].endswith("untracked.cpp"), 5)
    s = app.wait("未追跡は差分なし", lambda s: s["overview"]["added"] == 0 and s["overview"]["modified"] == 0 and s["overview"]["deleted"] == 0 and s, 5)
    c.ok("未追跡は差分なし", s["overview"]["added"] == 0 and s["overview"]["modified"] == 0 and s["overview"]["deleted"] == 0, s["overview"])


def file_colors(data_dir):
    with App(exe, data_dir, proj, shots=work, extra_env=git_env) as app:
        app.open(main, 0, 0)
        app.open(proj / "src/shape.h", 0, 0)
        app.open(main, 0, 0)
        res = app.ask("fileColor", kind="cpp", color="#ff3366")
        c.ok("色の変更", res["color"] == "#ff3366" and res["custom"], res)
        s = app.state()
        c.ok("状態に反映", s["fileColors"]["custom"].get("cpp") == "#ff3366", s["fileColors"]["custom"])
        app.shot("u9_custom_color")
        app.close()

    state_file = data_dir / "state.json"
    saved = json.loads(state_file.read_text("utf-8"))
    c.ok("state.json に保存", saved.get("fileColors", {}).get("cpp") == "#ff3366", saved.get("fileColors"))

    # 再起動しても色が保たれ、リセットで元に戻る
    with App(exe, data_dir, proj, shots=work, extra_env=git_env) as app:
        app.open(main, 0, 0)
        s = app.state()
        c.ok("再起動後も維持", s["fileColors"]["custom"].get("cpp") == "#ff3366", s["fileColors"]["custom"])
        res = app.ask("fileColor", kind="cpp", reset=True)
        c.ok("既定の色に戻す", not res["custom"], res)
        app.close()

    saved2 = json.loads(state_file.read_text("utf-8"))
    c.ok("リセットが state.json に反映", "cpp" not in saved2.get("fileColors", {}), saved2.get("fileColors"))


data_dir = work / "data"
with App(exe, data_dir, proj, shots=work, extra_env=git_env) as app:
    for f in (overview_git, occurrences):
        c.step(f.__name__, lambda: f(app))
    app.close()

c.step("file_colors", lambda: file_colors(data_dir))
c.finish()
