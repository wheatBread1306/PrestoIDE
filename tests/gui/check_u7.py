"""U7: Git (左の変更一覧、ボトムの履歴グラフと差分、コミット、外での操作)。  python tests/gui/check_u7.py --dir build-u7"""
import os
import subprocess

from guilib import App, Checker, make_project, setup

exe, work = setup("u7")
c = Checker()
proj = make_project(work / "proj 日本")
new_file = "新しい ファイル.txt"
git_env = dict(GIT_CONFIG_GLOBAL="NUL", GIT_CONFIG_NOSYSTEM="1", GIT_AUTHOR_NAME="t", GIT_AUTHOR_EMAIL="t@example.invalid",
               GIT_COMMITTER_NAME="t", GIT_COMMITTER_EMAIL="t@example.invalid")


def git(*args, cwd=None):
    return subprocess.run(["git", "-c", "core.quotepath=off", *args], cwd=cwd or proj, env=dict(os.environ, **git_env),
                          capture_output=True, check=True).stdout.decode("utf-8")


git("init", "-b", "main")
git("add", "-A")
git("commit", "-m", "first")
main = proj / "src/main.cpp"
main.write_text(main.read_text("utf-8").replace("int sum = 0;", "int sum = 1;"), "utf-8", newline="\n")
(proj / new_file).write_text("hello\n", "utf-8")
(proj / "src/shape.h").write_text("#pragma once\n", "utf-8")


def changes(app):
    # ソース管理を開く前から、エクスプローラーに印が付く。閉じたフォルダーには中の変更をまとめて出す
    m = app.wait("エクスプローラーの印", lambda s: len(s["treeMarks"]) >= 2 and s["treeMarks"], 20)
    c.ok("エクスプローラーの印", m.get("src") == "M" and m.get(new_file) == "?" and "CMakeLists.txt" not in m, m)
    app.open(main, 0, 0)
    m = app.wait("開いたフォルダーの中の印", lambda s: s["treeMarks"].get("main.cpp") and s["treeMarks"], 10)
    c.ok("開いたフォルダーの中の印", m.get("main.cpp") == "M" and m.get("shape.h") == "M" and m.get("src") == "M", m)
    app.shot("tree_marks")
    app.key("Alt+9")
    s = app.wait("左の Git と一覧", lambda s: s["left"] == "git" and len(s["git"]["entries"]) == 3 and s, 20)
    c.ok("枝の名前", s["git"]["branch"] == "main" and "main" in s["status"]["git"])
    c.ok("一覧の更新だけではボトムを開かない", s["panel"] == "", s["panel"])
    app.ask("git", select="src/main.cpp")
    s = app.wait("差分とボトム表示", lambda s: s["panel"] == "git" and "sum" in s["git"]["diff"] and s, 10)
    c.ok("差分", "int sum = 0;" in s["git"]["diff"] and "int sum = 1;" in s["git"]["diff"])
    app.shot("git")
    app.ask("git", select=new_file)
    app.wait("新しいファイルの差分", lambda s: "hello" in s["git"]["diff"], 10)


def commit(app):
    app.ask("git", check="src/shape.h", value=False)
    app.key("Ctrl+K")
    app.type('直した "引用"\n\n2 行目')
    app.key("Ctrl+Enter")
    app.wait("コミット", lambda s: [e["path"] for e in s["git"]["entries"]] == ["src/shape.h"], 20)
    body = git("log", "-1", "--format=%B").strip()
    c.ok("メッセージ", body == '直した "引用"\n\n2 行目', body)
    files = git("show", "--name-only", "--format=", "HEAD").splitlines()
    c.ok("選んだものだけ", sorted(files) == sorted(["src/main.cpp", new_file]), files)


def outside(app):
    git("checkout", "--", "src/shape.h")
    app.wait("外での操作に追いつく", lambda s: not s["git"]["entries"], 10)
    c.ok("外での操作に追いつく", True)


def history(app):
    # 枝を分けてマージした履歴を作る
    git("checkout", "-b", "feat")
    (proj / "feat.txt").write_text("from feat\n", "utf-8")
    git("add", "feat.txt")
    git("commit", "-m", "feat commit")
    git("checkout", "main")
    (proj / "main.txt").write_text("from main\n", "utf-8")
    git("add", "main.txt")
    git("commit", "-m", "main commit")
    git("merge", "--no-ff", "feat", "-m", "merge feat")

    app.command("git.history")
    s = app.wait("履歴グラフの読み込み",
                 lambda s: s["panel"] == "git" and s["git"]["history"]["rows"] >= 5 and
                 "merge feat" in s["git"]["history"]["subjects"] and s, 15)
    h = s["git"]["history"]
    c.ok("分岐とマージで列が 2 以上", h["columns"] >= 2, h)
    app.shot("git_history")

    app.ask("git", historySelect="feat commit")
    s = app.wait("コミット選択で差分が出る",
                 lambda s: "from feat" in s["git"]["diff"] and "Author:" in s["git"]["diff"] and s, 10)
    c.ok("コミットの情報と差分", "feat commit" in s["git"]["diff"] and "from feat" in s["git"]["diff"])
    app.shot("git_history_diff")

    # 外でのコミットに追いつく
    (proj / "outside.txt").write_text("outside\n", "utf-8")
    git("add", "outside.txt")
    git("commit", "-m", "outside commit")
    s = app.wait("外でのコミットに履歴が追いつく",
                 lambda s: s["git"]["history"]["subjects"][:1] == ["outside commit"] and s, 15)
    c.ok("外でのコミットが履歴に出る", s["git"]["history"]["subjects"][0] == "outside commit", s["git"]["history"])


def push(app):
    # 一時フォルダの bare リポジトリを origin にする (外のネットワークには一切送らない)
    bare = work / "origin.git"
    git("init", "--bare", "-b", "main", str(bare), cwd=work)
    git("remote", "add", "origin", str(bare))

    (proj / "publish.txt").write_text("before publish\n", "utf-8")
    git("add", "publish.txt")
    git("commit", "-m", "before publish")

    s = app.wait("未 push 一覧が出る (追跡先なし)",
                 lambda s: s["git"]["upstream"] == "" and s["git"]["unpushed"][:1] == ["before publish"] and s, 15)
    c.ok("未 push 一覧", "before publish" in s["git"]["unpushed"] and "outside commit" in s["git"]["unpushed"], s["git"]["unpushed"])
    app.shot("git_unpushed")

    # 未 push の行を選ぶと下の Git タブに差分が出る
    app.ask("git", unpushedSelect="before publish")
    s = app.wait("未 push コミットの差分",
                 lambda s: s["panel"] == "git" and "before publish" in s["git"]["diff"] and s, 10)
    c.ok("未 push の差分", "before publish" in s["git"]["diff"])

    # 追跡先なしの公開 (git push -u origin ...)
    app.command("git.push")
    s = app.wait("追跡先なしの公開",
                 lambda s: not s["git"]["pushing"] and s["git"]["upstream"] == "origin/main" and not s["git"]["unpushed"] and s, 20)
    c.ok("公開で追跡先が設定される", s["git"]["upstream"] == "origin/main" and not s["git"]["unpushed"], s["git"])
    c.ok("bare に main が届く", git("rev-parse", "refs/heads/main", cwd=bare).strip() == git("rev-parse", "HEAD").strip())

    # 追跡先ありの未 push と push 成功
    (proj / "push1.txt").write_text("pushed content\n", "utf-8")
    git("add", "push1.txt")
    git("commit", "-m", "push test 1")
    s = app.wait("追跡先ありの未 push 一覧",
                 lambda s: s["git"]["unpushed"] == ["push test 1"] and s, 15)
    c.ok("未 push が 1 件", s["git"]["unpushed"] == ["push test 1"], s["git"]["unpushed"])
    app.shot("git_push_ready")

    app.command("git.push")
    s = app.wait("push 成功",
                 lambda s: not s["git"]["pushing"] and not s["git"]["unpushed"] and s, 20)
    c.ok("push 後は未 push が 0 件", not s["git"]["unpushed"], s["git"])
    c.ok("bare が更新された", git("rev-parse", "refs/heads/main", cwd=bare).strip() == git("rev-parse", "HEAD").strip())
    app.shot("git_pushed")

    # 送り先が進んでいて拒否される場合
    other = work / "other"
    git("clone", str(bare), str(other), cwd=work)
    (other / "remote.txt").write_text("from remote\n", "utf-8")
    git("add", "remote.txt", cwd=other)
    git("commit", "-m", "remote ahead", cwd=other)
    git("push", "origin", "HEAD:refs/heads/main", cwd=other)

    (proj / "local.txt").write_text("from local\n", "utf-8")
    git("add", "local.txt")
    git("commit", "-m", "local diverge")
    app.wait("競合前の未 push 一覧", lambda s: s["git"]["unpushed"] == ["local diverge"], 15)

    app.command("git.push")
    s = app.wait("送り先が進んでいて拒否",
                 lambda s: not s["git"]["pushing"] and "先にプルが必要です" in s["git"]["output"] and s, 20)
    c.ok("拒否時に pull 案内が出る", "先にプルが必要です（ターミナルで git pull）" in s["git"]["output"], s["git"]["output"])
    c.ok("拒否後は未 push が残る", s["git"]["unpushed"] == ["local diverge"], s["git"]["unpushed"])
    app.shot("git_push_rejected")

    # origin/main から作った枝の push で、main を書き換えない
    before = git("rev-parse", "refs/heads/main", cwd=bare).strip()
    git("checkout", "-b", "topic", "--track", "origin/main")
    (proj / "topic.txt").write_text("topic\n", "utf-8")
    git("add", "topic.txt")
    git("commit", "-m", "topic commit")
    app.wait("別の枝の未 push", lambda s: s["git"]["branch"] == "topic" and s["git"]["unpushed"] == ["topic commit"], 15)
    app.shot("git_publish_topic")
    app.command("git.push")
    s = app.wait("同じ名前で公開", lambda s: not s["git"]["pushing"] and s["git"]["upstream"] == "origin/topic" and s, 20)
    c.ok("送り先の main は変わらない", git("rev-parse", "refs/heads/main", cwd=bare).strip() == before)
    c.ok("送り先に topic ができる", git("rev-parse", "refs/heads/topic", cwd=bare).strip() == git("rev-parse", "HEAD").strip())
    fork = work / "fork.git"
    git("init", "--bare", "-b", "main", str(fork), cwd=work)
    git("remote", "add", "fork", str(fork))
    git("config", "branch.topic.pushRemote", "fork")
    (proj / "topic.txt").write_text("topic 2\n", "utf-8")
    git("commit", "-am", "topic to fork")
    app.wait("フォークへ送る前", lambda s: s["git"]["unpushed"] == ["topic to fork"], 15)
    app.command("git.push")
    app.wait("フォークへの push", lambda s: not s["git"]["pushing"], 20)
    c.ok("pushRemote の設定に従う", git("rev-parse", "refs/heads/topic", cwd=fork).strip() == git("rev-parse", "HEAD").strip())
    c.ok("追跡先には送らない", git("rev-parse", "refs/heads/topic", cwd=bare).strip() == git("rev-parse", "HEAD~1").strip())


def branches(app):
    # 作って切り替える (名前は日本語と / を含む)
    app.ask("git", switchBranch="作業/side", create=True)
    app.wait("作って切り替え", lambda s: s["git"]["branch"] == "作業/side" and not s["git"]["switching"], 15)
    c.ok("新しいブランチに切り替わる", git("rev-parse", "--abbrev-ref", "HEAD").strip() == "作業/side")
    (proj / "topic.txt").write_text("on side\n", "utf-8")
    git("commit", "-am", "side commit")
    # 既にある名前や使えない名前では、今のブランチのまま
    app.ask("git", switchBranch="作業/side", create=True)
    s = app.wait("同じ名前は失敗", lambda s: not s["git"]["switching"] and s["git"]["output"] and s, 15)
    c.ok("既存の名前では作れない", s["git"]["branch"] == "作業/side" and "already" in s["git"]["output"].lower(), s["git"]["output"])
    app.ask("git", switchBranch="bad name", create=True)
    s = app.wait("使えない名前は失敗", lambda s: not s["git"]["switching"], 15)
    c.ok("使えない名前では切り替わらない", git("rev-parse", "--abbrev-ref", "HEAD").strip() == "作業/side")
    # 戻る。ファイルは切り替え先の内容になる
    app.ask("git", switchBranch="topic")
    app.wait("topic へ戻る", lambda s: s["git"]["branch"] == "topic" and not s["git"]["switching"], 15)
    c.ok("ファイルが切り替わる", (proj / "topic.txt").read_text("utf-8").strip() == "topic 2")
    # 作業中の変更で失敗したら、強制せずに理由を見せる
    (proj / "topic.txt").write_text("my edit\n", "utf-8")
    app.wait("変更が一覧に出る", lambda s: any(e["path"] == "topic.txt" for e in s["git"]["entries"]), 15)
    app.ask("git", switchBranch="作業/side")
    s = app.wait("衝突で失敗", lambda s: not s["git"]["switching"] and s["git"]["output"] and s, 15)
    c.ok("失敗しても今のブランチのまま", s["git"]["branch"] == "topic" and git("rev-parse", "--abbrev-ref", "HEAD").strip() == "topic")
    c.ok("作業中の変更は消えない", (proj / "topic.txt").read_text("utf-8").strip() == "my edit")
    c.ok("git の理由が出る", "topic.txt" in s["git"]["output"], s["git"]["output"])
    git("checkout", "--", "topic.txt")


def pull(app):
    # 二つ目のクローンから origin (一時フォルダの bare) の topic を進める。ネットワークには出ない
    other = work / "other"
    bare = work / "origin.git"
    assert git("rev-parse", "--abbrev-ref", "HEAD").strip() == "topic"
    git("fetch", "origin", cwd=other)
    git("checkout", "-B", "topic", "origin/topic", cwd=other)
    (other / "topic.txt").write_text("from other 1\n", "utf-8")
    git("commit", "-am", "other topic 1", cwd=other)
    git("push", "origin", "topic", cwd=other)
    git("reset", "--hard", "origin/topic")  # フォークだけに送ったコミットを外し、origin と同じところから始める
    app.open(proj / "topic.txt", 0, 0)
    local = git("rev-parse", "HEAD").strip()

    # フェッチ: 追跡ブランチだけが進み、作業ツリーと HEAD は変わらない
    app.ask("git", fetch=True)
    s = app.wait("フェッチ", lambda s: not s["git"]["syncing"] and "\u2193" in s["status"]["git"] and s, 20)
    c.ok("フェッチで追跡ブランチが進む", git("rev-parse", "origin/topic").strip() == git("rev-parse", "refs/heads/topic", cwd=bare).strip())
    c.ok("フェッチは HEAD とファイルを変えない", git("rev-parse", "HEAD").strip() == local and (proj / "topic.txt").read_text("utf-8").strip() == "topic")
    app.shot("git_fetched")

    # プル: fast-forward で取り込み、開いているエディターにも反映される
    app.ask("git", pull=True)
    s = app.wait("プル", lambda s: not s["git"]["syncing"] and "\u2193" not in s["status"]["git"] and s, 20)
    c.ok("プルで HEAD が進む", git("rev-parse", "HEAD").strip() == git("rev-parse", "origin/topic").strip())
    c.ok("マージコミットは作らない", len(git("rev-list", "--parents", "-1", "HEAD").split()) == 2)
    c.ok("ファイルが更新される", (proj / "topic.txt").read_text("utf-8").strip() == "from other 1")
    s = app.wait("開いているエディターが更新される", lambda s: app.text().strip() == "from other 1" and s, 10)
    c.ok("プルの結果が出る", "topic.txt" in s["git"]["output"], s["git"]["output"])
    app.shot("git_pulled")

    # もう一度プル: 何も変わらない
    head = git("rev-parse", "HEAD").strip()
    app.ask("git", pull=True)
    app.wait("最新のままプル", lambda s: not s["git"]["syncing"], 20)
    c.ok("最新のときは何も変えない", git("rev-parse", "HEAD").strip() == head)

    # 分かれた履歴: 強制せず、git の理由を見せる
    (other / "other.txt").write_text("remote side\n", "utf-8")
    git("add", "other.txt", cwd=other)
    git("commit", "-m", "other topic 2", cwd=other)
    git("push", "origin", "topic", cwd=other)
    (proj / "mine.txt").write_text("local side\n", "utf-8")
    git("add", "mine.txt")
    git("commit", "-m", "mine diverged")
    mine = git("rev-parse", "HEAD").strip()
    app.ask("git", fetch=True)
    app.wait("分かれる前のフェッチ", lambda s: not s["git"]["syncing"], 20)
    app.ask("git", pull=True)
    s = app.wait("分かれていて失敗", lambda s: not s["git"]["syncing"] and s["git"]["output"] and s, 20)
    c.ok("分かれたときは何も変えない", git("rev-parse", "HEAD").strip() == mine and not (proj / "other.txt").exists())
    c.ok("マージの途中にならない", not (proj / ".git" / "MERGE_HEAD").exists() and not git("status", "--porcelain"))
    c.ok("git の理由が出る", "fast-forward" in s["git"]["output"].lower() or "diverge" in s["git"]["output"].lower(), s["git"]["output"])

    # 作業中の変更が上書きされるときも、強制しない
    git("reset", "--hard", "origin/topic~1")
    (other / "topic.txt").write_text("from other 3\n", "utf-8")
    git("commit", "-am", "other topic 3", cwd=other)
    git("pull", "--no-rebase", "--no-edit", cwd=other)
    git("push", "origin", "topic", cwd=other)
    app.ask("git", fetch=True)
    app.wait("上書き前のフェッチ", lambda s: not s["git"]["syncing"], 20)
    (proj / "topic.txt").write_text("my edit\n", "utf-8")
    app.wait("変更が一覧に出る", lambda s: any(e["path"] == "topic.txt" for e in s["git"]["entries"]), 15)
    before = git("rev-parse", "HEAD").strip()
    app.ask("git", pull=True)
    s = app.wait("上書きで失敗", lambda s: not s["git"]["syncing"] and s["git"]["output"] and s, 20)
    c.ok("上書きされるときは何も変えない", git("rev-parse", "HEAD").strip() == before and (proj / "topic.txt").read_text("utf-8").strip() == "my edit")
    c.ok("git の理由が出る (上書き)", "topic.txt" in s["git"]["output"], s["git"]["output"])
    git("checkout", "--", "topic.txt")

    # 追跡先がなくても、フェッチはできる。プルは何もしない
    git("branch", "--unset-upstream")
    app.wait("追跡先なし", lambda s: s["git"]["upstream"] == "", 15)
    before = git("rev-parse", "HEAD").strip()
    app.ask("git", pull=True)
    c.ok("追跡先なしのプルは何もしない", not app.state()["git"]["syncing"] and git("rev-parse", "HEAD").strip() == before)
    app.ask("git", fetch=True)
    app.wait("追跡先なしのフェッチ", lambda s: not s["git"]["syncing"], 20)
    c.ok("追跡先なしでもフェッチできる", git("rev-parse", "origin/topic").strip() == git("rev-parse", "refs/heads/topic", cwd=bare).strip())


def discard(app):
    # 1 ファイルずつ捨てる。ほかのファイルの変更には触れない (一時のリポジトリだけ)
    names = ["d mod.txt", "d del.txt", "d stage.txt", "d other.txt", "d [x].txt"]
    for n in names:
        (proj / n).write_text("base\n", "utf-8")
    git("add", "-A")
    git("commit", "-m", "discard base")
    app.wait("破棄の準備", lambda s: not s["git"]["entries"], 15)
    (proj / "d mod.txt").write_text("edited\n", "utf-8")
    (proj / "d del.txt").unlink()
    (proj / "d stage.txt").write_text("staged\n", "utf-8")
    git("add", "d stage.txt")
    (proj / "d stage.txt").write_text("staged then edited\n", "utf-8")
    (proj / "d other.txt").write_text("other edit\n", "utf-8")
    (proj / "d [x].txt").write_text("glob edit\n", "utf-8")
    (proj / "d new.txt").write_text("brand new\n", "utf-8")
    (proj / "d untracked.txt").write_text("keep? no\n", "utf-8")
    (proj / "d added.txt").write_text("added\n", "utf-8")
    git("add", "d added.txt")
    git("mv", "d other.txt", "d renamed.txt")
    app.wait("変更が一覧に出る", lambda s: len(s["git"]["entries"]) >= 8, 15)
    app.key("Alt+9")
    head = git("rev-parse", "HEAD").strip()

    def entry_paths():
        return sorted(e["path"] for e in app.state()["git"]["entries"])

    def ask_discard(path, button):
        app.ask("git", select=path)
        app.command("git.discard")
        d = app.wait("破棄の確認", lambda s: s["dialog"], 5)
        app.shot("git_discard_confirm")
        if button is None:
            app.ask("dialog", button=-1)
        else:
            app.ask("dialog", button=button)
        app.wait("確認が閉じる", lambda s: s["dialog"] is None, 5)
        return d

    # キャンセル: 何も変わらない
    d = ask_discard("d mod.txt", 0)
    c.ok("確認にファイル名と元に戻せない旨", "d mod.txt" in d["title"] and "元に戻せません" in d["detail"], d)
    c.ok("キャンセルでは何も捨てない", (proj / "d mod.txt").read_text("utf-8") == "edited\n")
    ask_discard("d mod.txt", None)
    c.ok("Esc でも何も捨てない", (proj / "d mod.txt").read_text("utf-8") == "edited\n")

    # 変更したファイル (開いているエディターも読み直される)
    app.open(proj / "d mod.txt", 0, 0)
    ask_discard("d mod.txt", 1)
    app.wait("変更を捨てる", lambda s: "d mod.txt" not in [e["path"] for e in s["git"]["entries"]], 15)
    c.ok("変更したファイルが戻る", (proj / "d mod.txt").read_text("utf-8") == "base\n")
    app.wait("エディターが読み直される", lambda s: app.text().strip() == "base", 10)

    # 削除したファイル
    ask_discard("d del.txt", 1)
    app.wait("削除を捨てる", lambda s: "d del.txt" not in [e["path"] for e in s["git"]["entries"]], 15)
    c.ok("削除したファイルが戻る", (proj / "d del.txt").read_text("utf-8") == "base\n")

    # ステージ済み + その後の編集: 両方戻る
    ask_discard("d stage.txt", 1)
    app.wait("ステージ済みを捨てる", lambda s: "d stage.txt" not in [e["path"] for e in s["git"]["entries"]], 15)
    c.ok("ステージ済みの変更も戻る", (proj / "d stage.txt").read_text("utf-8") == "base\n" and not git("diff", "--cached", "--name-only", "--", "d stage.txt").strip())

    # glob の文字を含む名前: 同じ形のほかのファイルに広がらない
    ask_discard("d [x].txt", 1)
    app.wait("glob 名を捨てる", lambda s: "d [x].txt" not in [e["path"] for e in s["git"]["entries"]], 15)
    c.ok("括弧つきの名前だけ戻る", (proj / "d [x].txt").read_text("utf-8") == "base\n")

    # 新しく追加したファイル: 消える。文言も削除
    d = ask_discard("d added.txt", 1)
    c.ok("追加したファイルは削除と書く", "削除" in d["title"] or "削除" in d["detail"], d)
    app.wait("追加を捨てる", lambda s: "d added.txt" not in [e["path"] for e in s["git"]["entries"]], 15)
    c.ok("追加したファイルが消える", not (proj / "d added.txt").exists() and not git("ls-files", "d added.txt").strip())

    # 未追跡: 専用の文言で、そのファイルだけ消える
    d = ask_discard("d untracked.txt", 0)
    c.ok("未追跡は削除と書く", "削除" in d["title"] and "管理外" in d["detail"] and d["buttons"][1] == "削除する", d)
    c.ok("未追跡もキャンセルでは消えない", (proj / "d untracked.txt").exists())
    ask_discard("d untracked.txt", 1)
    app.wait("未追跡を消す", lambda s: "d untracked.txt" not in [e["path"] for e in s["git"]["entries"]], 15)
    c.ok("未追跡のファイルが消える", not (proj / "d untracked.txt").exists())
    c.ok("ほかの未追跡ファイルは残る", (proj / "d new.txt").read_text("utf-8") == "brand new\n")

    # 名前の変更: 元の名前に戻り、新しい名前は消える
    d = ask_discard("d renamed.txt", 1)
    app.wait("名前の変更を捨てる", lambda s: "d renamed.txt" not in [e["path"] for e in s["git"]["entries"]], 15)
    c.ok("名前の変更が戻る", (proj / "d other.txt").read_text("utf-8") == "base\n" and not (proj / "d renamed.txt").exists())

    # ほかのファイルの変更には触れていない。コミットも変わらない
    c.ok("ほかの変更は残る", entry_paths() == ["d new.txt"] or "d new.txt" in entry_paths(), entry_paths())
    c.ok("HEAD は変わらない", git("rev-parse", "HEAD").strip() == head)
    s = app.state()
    c.ok("破棄が終わっている", not s["git"]["discarding"] and s["dialog"] is None)
    app.shot("git_discarded")


def amend(app):
    # 直前のコミットを直す。一時のリポジトリだけ。ここで作るコミットのメッセージに署名の行は付けない
    git("checkout", "-b", "amend-test")
    app.wait("amend の準備", lambda s: s["git"]["branch"] == "amend-test" and not s["git"]["committing"], 15)
    (proj / "am base.txt").write_text("base\n", "utf-8")
    git("add", "am base.txt")
    git("commit", "-m", "amend target")
    app.wait("amend 対象のコミット", lambda s: s["git"]["unpushed"][:1] == ["amend target"], 15)
    app.key("Alt+9")

    def paths():
        return [e["path"] for e in app.state()["git"]["entries"]]

    def uncheck_all():
        for p in paths():
            app.ask("git", check=p, value=False)

    count = int(git("rev-list", "--count", "HEAD").strip())
    # 直前のメッセージが欄に入る
    app.ask("git", setMessage="書きかけ")
    app.ask("git", amend=True)
    s = app.wait("メッセージが入る", lambda s: s["git"]["amend"] and s["git"]["message"] == "amend target" and s, 10)
    c.ok("amend でメッセージが欄に入る", s["git"]["message"] == "amend target", s["git"]["message"])
    app.shot("git_amend")
    # 切ると書きかけに戻る
    app.ask("git", amend=False)
    s = app.wait("書きかけに戻る", lambda s: not s["git"]["amend"] and s["git"]["message"] == "書きかけ" and s, 10)
    c.ok("amend を切ると書きかけが戻る", s["git"]["message"] == "書きかけ", s["git"]["message"])

    # メッセージだけ直す (ファイルを選ばない)
    app.ask("git", amend=True)
    app.wait("メッセージが入る 2", lambda s: s["git"]["message"] == "amend target", 10)
    uncheck_all()
    app.ask("git", setMessage="reworded 日本語\n\n2 行目")
    app.ask("git", commit=True)
    app.wait("reword 完了", lambda s: not s["git"]["committing"] and not s["git"]["amend"] and s["git"]["unpushed"][:1] == ["reworded 日本語"], 20)
    body = git("log", "-1", "--format=%B").strip()
    c.ok("メッセージだけ直る", body == "reworded 日本語\n\n2 行目", body)
    c.ok("コミット数は増えない (reword)", int(git("rev-list", "--count", "HEAD").strip()) == count)
    c.ok("reword はファイルを変えない", git("show", "--name-only", "--format=", "HEAD").splitlines() == ["am base.txt"])

    # ファイルを足す
    (proj / "am added.txt").write_text("added\n", "utf-8")
    app.wait("足すファイルが一覧に出る", lambda s: "am added.txt" in [e["path"] for e in s["git"]["entries"]], 15)
    uncheck_all()
    app.ask("git", check="am added.txt", value=True)
    app.ask("git", amend=True)
    app.wait("メッセージが入る 3", lambda s: s["git"]["message"] == "reworded 日本語\n\n2 行目", 10)
    app.ask("git", commit=True)
    app.wait("ファイルを足す", lambda s: not s["git"]["committing"] and "am added.txt" not in [e["path"] for e in s["git"]["entries"]], 20)
    files = sorted(git("show", "--name-only", "--format=", "HEAD").splitlines())
    c.ok("選んだファイルが直前のコミットに入る", files == ["am added.txt", "am base.txt"], files)
    c.ok("コミット数は増えない (足す)", int(git("rev-list", "--count", "HEAD").strip()) == count)
    c.ok("メッセージは保たれる", git("log", "-1", "--format=%B").strip() == "reworded 日本語\n\n2 行目")

    # push 済み: 確認が出る。キャンセルなら何も変えない。OK でも force push はしない
    bare = work / "origin.git"
    git("push", "origin", "amend-test")
    before = git("rev-parse", "HEAD").strip()
    (proj / "am later.txt").write_text("later\n", "utf-8")
    app.wait("後のファイルが一覧に出る", lambda s: "am later.txt" in [e["path"] for e in s["git"]["entries"]], 15)
    uncheck_all()
    app.ask("git", check="am later.txt", value=True)
    app.ask("git", amend=True)
    app.wait("メッセージが入る 4", lambda s: s["git"]["amend"] and s["git"]["message"] != "", 10)
    app.ask("git", commit=True)
    d = app.wait("push 済みの確認", lambda s: s["dialog"], 10)
    app.shot("git_amend_pushed_confirm")
    c.ok("確認が force push に触れる", "force push" in d["detail"] and "プッシュ済み" in d["title"], d)
    app.ask("dialog", button=0)
    app.wait("確認が閉じる", lambda s: s["dialog"] is None and not s["git"]["committing"], 10)
    c.ok("キャンセルでは何も変えない", git("rev-parse", "HEAD").strip() == before)
    app.ask("git", commit=True)
    app.wait("もう一度確認", lambda s: s["dialog"], 10)
    app.ask("dialog", button=1)
    app.wait("push 済みを修正", lambda s: not s["git"]["committing"] and not s["git"]["amend"] and "am later.txt" not in [e["path"] for e in s["git"]["entries"]], 20)
    c.ok("確認後は修正される", git("rev-parse", "HEAD").strip() != before)
    c.ok("コミット数は増えない (push 済み)", int(git("rev-list", "--count", "HEAD").strip()) == count)
    c.ok("force push はされない (bare は元のまま)", git("rev-parse", "refs/heads/amend-test", cwd=bare).strip() == before)

    # まだコミットがない枝では修正できない
    git("checkout", "--orphan", "amend-empty")
    app.wait("コミットのない枝", lambda s: s["git"]["branch"] == "amend-empty", 15)
    app.ask("git", amend=True)
    s = app.wait("コミットがなければ amend は入らない", lambda s: not s["git"]["amend"] and s, 10)
    c.ok("コミットがない枝では amend を断る", not s["git"]["amend"])
    git("checkout", "-f", "amend-test")
    app.wait("元の枝に戻る", lambda s: s["git"]["branch"] == "amend-test", 15)

    # マージコミットは修正しない
    git("checkout", "-b", "amend-merge-a")
    (proj / "am merge a.txt").write_text("a\n", "utf-8")
    git("add", "-A")
    git("commit", "-m", "merge side")
    git("checkout", "amend-test")
    (proj / "am merge b.txt").write_text("b\n", "utf-8")
    git("add", "-A")
    git("commit", "-m", "merge main side")
    git("merge", "--no-ff", "amend-merge-a", "-m", "amend merge commit")
    app.wait("マージコミットが先頭", lambda s: s["git"]["unpushed"][:1] == ["amend merge commit"], 15)
    merged = git("rev-parse", "HEAD").strip()
    app.ask("git", amend=True)
    s = app.wait("マージには amend が入らない", lambda s: not s["git"]["amend"] and s, 10)
    c.ok("マージコミットは断る", not s["git"]["amend"] and git("rev-parse", "HEAD").strip() == merged)


def stash(app):
    # 一時のリポジトリだけ。変更と未追跡を退避し、適用・取り出し・削除・衝突を確かめる
    git("checkout", "-f", "-B", "stash-test")
    app.wait("stash の準備", lambda s: s["git"]["branch"] == "stash-test" and not s["git"]["entries"], 15)
    (proj / "st base.txt").write_text("base\n", "utf-8")
    git("add", "-A")
    git("commit", "-m", "stash base")
    app.wait("stash の土台", lambda s: not s["git"]["entries"], 15)

    def stashes():
        return [l for l in git("stash", "list", "--format=%gs").splitlines() if l]

    def wait_count(n):
        app.wait("退避が %d 件になる" % n, lambda s: len(stashes()) == n and not s["git"]["stashing"], 15)

    (proj / "st base.txt").write_text("modified\n", "utf-8")
    (proj / "st new 日本.txt").write_text("untracked\n", "utf-8")
    app.wait("変更が一覧に出る", lambda s: len(s["git"]["entries"]) >= 2, 15)
    app.ask("git", stash="メモ 1")
    app.wait("退避した", lambda s: not s["git"]["stashing"] and not s["git"]["entries"], 15)
    c.ok("退避で作業ツリーがきれいになる", git("status", "--porcelain").strip() == "")
    c.ok("変更と未追跡が戻っている", (proj / "st base.txt").read_text("utf-8") == "base\n" and not (proj / "st new 日本.txt").exists())
    c.ok("メッセージ付きで退避される", len(stashes()) == 1 and stashes()[0].endswith("メモ 1"), stashes())
    # 変更がなければ何も作らない
    app.ask("git", stash="")
    app.wait("空の退避の通知", lambda s: not s["git"]["stashing"], 15)
    c.ok("変更がなければ退避は増えない", len(stashes()) == 1)

    # 適用: 変更が戻り、退避は残る
    app.ask("git", stashOp="apply", index=0)
    app.wait("適用で変更が戻る", lambda s: not s["git"]["stashing"] and len(s["git"]["entries"]) >= 2, 15)
    c.ok("適用で内容が戻る", (proj / "st base.txt").read_text("utf-8") == "modified\n" and (proj / "st new 日本.txt").exists())
    c.ok("適用では退避が残る", len(stashes()) == 1)
    git("checkout", "--", "st base.txt")
    (proj / "st new 日本.txt").unlink()
    app.wait("戻して片付ける", lambda s: not s["git"]["entries"], 15)

    # 取り出し: 戻って、退避が消える
    app.ask("git", stashOp="pop", index=0)
    app.wait("取り出しで変更が戻る", lambda s: not s["git"]["stashing"] and len(s["git"]["entries"]) >= 2, 15)
    c.ok("取り出しで退避が消える", stashes() == [])
    c.ok("取り出しで内容が戻る", (proj / "st base.txt").read_text("utf-8") == "modified\n" and (proj / "st new 日本.txt").exists())

    # 削除: 確認コマンドの経路は ui::pick と confirm。ここでは操作そのものを確かめる
    app.ask("git", stash="捨てる")
    wait_count(1)
    app.ask("git", stashOp="drop", index=0)
    wait_count(0)
    c.ok("削除で退避が消える", stashes() == [])
    c.ok("削除しても作業ツリーは変わらない", git("status", "--porcelain").strip() == "")

    # コマンド: 一覧 → 選ぶ → 操作の確認。削除はもう一度確認する
    (proj / "st base.txt").write_text("for command\n", "utf-8")
    app.wait("コマンド用の変更", lambda s: s["git"]["entries"], 15)
    app.ask("git", stash="コマンド")
    wait_count(1)
    app.command("git.stashApply")
    p = app.wait("退避の一覧", lambda s: s["pick"] and s["pick"]["visible"] and s["pick"], 10)
    c.ok("一覧にメッセージと参照が出る", any("コマンド" in v for v in p["visible"]), p["visible"])
    app.shot("git_stash_pick")
    app.key("Enter")
    d = app.wait("操作の確認", lambda s: s["dialog"], 10)
    app.shot("git_stash_action")
    c.ok("操作の確認に 4 つのボタン", len(d["buttons"]) == 4, d)
    app.ask("dialog", button=3)
    d = app.wait("削除の確認", lambda s: s["dialog"] and s["dialog"]["title"] != d["title"] and s["dialog"], 10)
    app.shot("git_stash_drop_confirm")
    app.ask("dialog", button=0)
    app.wait("確認が閉じる", lambda s: s["dialog"] is None, 10)
    c.ok("キャンセルでは削除しない", len(stashes()) == 1)
    app.command("git.stashApply")
    app.wait("退避の一覧 2", lambda s: s["pick"] and s["pick"]["visible"], 10)
    app.key("Enter")
    app.wait("操作の確認 2", lambda s: s["dialog"], 10)
    app.ask("dialog", button=3)
    app.wait("削除の確認 2", lambda s: s["dialog"] and len(s["dialog"]["buttons"]) == 2, 10)
    app.ask("dialog", button=1)
    app.wait("削除が終わる", lambda s: s["dialog"] is None and not s["git"]["stashing"], 10)
    c.ok("確認すると削除される", stashes() == [])

    # 取り出しで衝突: 退避は残り、git の説明が出る
    git("checkout", "--", "st base.txt")
    (proj / "st base.txt").write_text("stashed side\n", "utf-8")
    app.wait("衝突用の変更", lambda s: s["git"]["entries"], 15)
    app.ask("git", stash="衝突")
    wait_count(1)
    (proj / "st base.txt").write_text("committed side\n", "utf-8")
    git("commit", "-am", "diverge")
    app.wait("衝突の土台", lambda s: not s["git"]["entries"], 15)
    app.ask("git", stashOp="pop", index=0)
    s = app.wait("衝突で失敗", lambda s: not s["git"]["stashing"] and s["git"]["output"] and s, 15)
    c.ok("衝突しても退避は残る", len(stashes()) == 1 and stashes()[0].endswith("衝突"), stashes())
    c.ok("git の説明が出る", "conflict" in s["git"]["output"].lower(), s["git"]["output"])
    git("checkout", "-f", "HEAD", "--", "st base.txt")
    git("stash", "drop")


with App(exe, work / "data", proj, shots=work, extra_env=git_env) as app:
    for f in (changes, commit, outside, history, push, branches, pull, discard, amend, stash):
        c.step(f.__name__, lambda: f(app))
c.finish()
