"""U14: キャッシュと CMake 生成ファイルの削除。  python tests/gui/check_u14.py --dir build-dev"""
import time

from guilib import App, Checker, make_project, setup

exe, work = setup("u14")
c = Checker()
proj = make_project(work / "proj")
data = work / "data"
main = proj / "src/main.cpp"
build_dir = proj / "cmake-build-presto-debug"


def shot_dialog(app, name):
    app.shot(name)
    for hwnd, _ in app.windows():
        if hwnd != app.hwnd:
            app.shot(f"{name}_window", hwnd)


def wait_build_ok(app, label):
    app.key("Ctrl+F9")
    app.wait(f"{label} 開始", lambda s: s["build"]["building"] or (s["build"]["last"] and s["build"]["last"]["ok"]), 15)
    s = app.wait(f"{label} 完了", lambda s: not s["build"]["building"] and s["build"]["last"] and s["build"]["last"]["ok"] and s, 120)
    return s


def test_menu_and_header(app):
    app.open(main, 0, 0)
    s = app.wait("初期構成", lambda s: s["build"]["state"] in ("ready", "failed") and s, 120)
    c.ok("初期構成に成功", s["build"]["state"] == "ready", s["problems"])
    wait_build_ok(app, "初期ビルド")
    c.ok("ビルド先が存在する", (build_dir / "CMakeCache.txt").exists())

    m = app.ask("menu")
    submenus = {i["text"]: i.get("children", []) for i in m["items"] if i.get("children")}
    build_ids = [ch["id"] for ch in submenus.get("ビルド", [])]
    tail = ["build.reconfigure", "", "build.clearCache", "build.removeFiles", "build.clearAppCache"]
    in_menu = any(build_ids[i:i + len(tail)] == tail for i in range(len(build_ids)))  # 後ろに別の項目が増えてもよい
    c.ok("ビルドメニューに 3 コマンドが区切り付きで並ぶ", in_menu, build_ids)

    app.command("panel.cmake")
    c.ok("CMake パネルが開く", app.state()["panel"] == "cmake")
    app.shot("cmake_header")


def test_clear_cache(app):
    app.command("build.clearCache")
    d = app.wait("キャッシュ削除の確認", lambda s: s["dialog"], 10)
    c.ok("確認ボタンはやめる・削除", d["buttons"] == ["やめる", "削除"], d["buttons"])
    c.ok("パス・合計・注意書きがある",
         "CMakeCache.txt" in d["detail"] and "合計:" in d["detail"] and "次のビルドは時間がかかります" in d["detail"],
         d["detail"])
    shot_dialog(app, "confirm_clear_cache")

    # やめる (番号 0)
    app.ask("dialog", button=0)
    app.wait("確認を閉じる", lambda s: s["dialog"] is None, 5)
    app.wait("掃除終了 (やめる)", lambda s: not s["build"]["cleaning"], 5)
    c.ok("やめると CMakeCache.txt が残る", (build_dir / "CMakeCache.txt").exists())

    # 削除 (番号 1)
    app.command("build.clearCache")
    app.wait("キャッシュ削除の確認 (実行)", lambda s: s["dialog"], 10)
    app.ask("dialog", button=1)
    app.wait("確認を閉じる (実行)", lambda s: s["dialog"] is None, 5)
    s = app.wait("キャッシュ削除と再構成の完了",
                 lambda s: not s["build"]["cleaning"] and s["build"]["state"] == "ready" and "空きました" in s["build"]["cmake"] and s,
                 120)
    c.ok("CMake パネルに空いた容量が出る", "空きました" in s["build"]["cmake"], s["build"]["cmake"][-200:])
    c.ok("再構成されて CMakeCache.txt がある", (build_dir / "CMakeCache.txt").exists())
    app.shot("cmake_after_clear_cache")

    wait_build_ok(app, "キャッシュ削除後のビルド")
    c.ok("キャッシュ削除後のビルド成功", True)


def test_remove_files(app):
    app.command("build.removeFiles")
    d = app.wait("生成ファイル削除の確認", lambda s: s["dialog"], 10)
    c.ok("生成ファイル確認の内容",
         d["buttons"] == ["やめる", "削除"] and "cmake-build-presto-debug" in d["detail"] and "次のビルドは時間がかかります" in d["detail"],
         d["detail"])
    shot_dialog(app, "confirm_remove_files")

    # Esc でやめる
    app.key("Esc")
    app.wait("確認を閉じる (Esc)", lambda s: s["dialog"] is None, 5)
    app.wait("掃除終了 (Esc)", lambda s: not s["build"]["cleaning"], 5)
    c.ok("Esc でやめるとビルド先が残る", build_dir.exists())

    # 削除
    app.command("build.removeFiles")
    app.wait("生成ファイル削除の確認 (実行)", lambda s: s["dialog"], 10)
    app.ask("dialog", button=1)
    app.wait("確認を閉じる (削除)", lambda s: s["dialog"] is None, 5)
    s = app.wait("生成ファイル削除の完了",
                 lambda s: not s["build"]["cleaning"] and "CMake の生成ファイルを削除しました" in s["build"]["cmake"] and s,
                 30)
    c.ok("ビルド先フォルダが消えた", not build_dir.exists())
    c.ok("状態が構成失敗や構成中になっていない", s["build"]["state"] == "ready", s["build"]["state"])
    c.ok("clangd 停止の警告が出ていない", not any(n["id"] == "clangd" for n in s["notices"]), s["notices"])
    c.ok("ターゲットの一覧は残る", "hello" in app.state()["target"]["items"], app.state()["target"])

    # 少し待っても自動では作り直されない
    time.sleep(0.8)
    app.shot("cmake_after_remove_files")
    c.ok("自動では作り直されない", not build_dir.exists())

    # 次のビルドで作り直されて成功
    wait_build_ok(app, "生成ファイル削除後のビルド")
    c.ok("ビルドで作り直されて成功", (build_dir / "CMakeCache.txt").exists())


def test_clear_app_cache(app):
    dummy = data / "builds" / "dummy.tmp"
    dummy.parent.mkdir(parents=True, exist_ok=True)
    dummy.write_text("dummy", "utf-8")
    keep_state = data / "state.json"
    if not keep_state.exists():
        keep_state.write_text("{}", "utf-8")

    app.command("build.clearAppCache")
    d = app.wait("アプリキャッシュ削除の確認", lambda s: s["dialog"], 10)
    c.ok("アプリキャッシュ確認の内容",
         d["buttons"] == ["やめる", "削除"] and "合計:" in d["detail"] and "構成をやり直します" in d["detail"],
         d["detail"])
    shot_dialog(app, "confirm_clear_app_cache")

    # やめる
    app.ask("dialog", button=0)
    app.wait("確認を閉じる (アプリキャッシュやめる)", lambda s: s["dialog"] is None, 5)
    app.wait("掃除終了 (アプリキャッシュやめる)", lambda s: not s["build"]["cleaning"], 5)
    c.ok("やめるとキャッシュが残る", dummy.exists())

    # 削除
    app.command("build.clearAppCache")
    app.wait("アプリキャッシュ削除の確認 (実行)", lambda s: s["dialog"], 10)
    app.ask("dialog", button=1)
    app.wait("確認を閉じる (アプリキャッシュ削除)", lambda s: s["dialog"] is None, 5)
    s = app.wait("アプリキャッシュ削除の完了",
                 lambda s: not s["build"]["cleaning"] and "PrestoIDE のキャッシュを削除しました" in s["build"]["cmake"] and s,
                 30)
    c.ok("builds が消えた", not dummy.exists())
    c.ok("toolchain-msvc.json が消えた", not (data / "toolchain-msvc.json").exists())
    c.ok("state.json は残る", keep_state.exists())
    c.ok("clangd 停止の警告が出ていない", not any(n["id"] == "clangd" for n in s["notices"]), s["notices"])

    wait_build_ok(app, "アプリキャッシュ削除後のビルド")
    c.ok("アプリキャッシュ削除後のビルド成功", True)


def test_welcome_clear_app_cache():
    empty_data = work / "data-empty"
    marker = empty_data / "builds" / "stale.bin"
    marker.parent.mkdir(parents=True, exist_ok=True)
    marker.write_bytes(b"12345678")
    with App(exe, empty_data, shots=work) as app:
        c.ok("フォルダなし画面で起動", app.state()["welcome"] is True)
        app.command("build.clearAppCache")
        app.wait("フォルダなし確認", lambda s: s["dialog"], 10)
        app.ask("dialog", button=1)
        app.wait("フォルダなし削除完了", lambda s: s["dialog"] is None and not s["build"]["cleaning"], 30)
        c.ok("フォルダなしでもキャッシュ削除できる", not marker.exists())


with App(exe, data, proj, shots=work) as app:
    for fn in (test_menu_and_header, test_clear_cache, test_remove_files, test_clear_app_cache):
        c.step(fn.__name__, lambda: fn(app))

c.step("test_welcome_clear_app_cache", test_welcome_clear_app_cache)
c.finish()
