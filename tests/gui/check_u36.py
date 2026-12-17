"""U36: DSP スコープの VST3 ホスト (ビルドした VST3 を一覧に出して測る、パラメーター、起動チェック、プラグインの画面)。
python tests/gui/check_u36.py --dir build-dev

tests/dsp_fixtures/vst3_gain のテスト用プラグイン (ゲインと R の遅延) を CMake で .vst3 として作り、IDE で開いて測る。
画面の操作は、プラグインのウィンドウへの PostMessage だけ (SendInput、マウス移動、前面化はしない)。
プラグインの画面 (IPlugView のウィンドウ) は、テストのときは最背面に置かれる。
"""
import ctypes
from ctypes import wintypes
import re
import shutil
import time

from guilib import App, Checker, ROOT, capture, setup

user32 = ctypes.WinDLL("user32", use_last_error=True)
user32.GetWindowRect.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.RECT)]
user32.GetClassNameW.argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]
WNDENUMPROC = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
user32.EnumChildWindows.argtypes = [wintypes.HWND, WNDENUMPROC, wintypes.LPARAM]
user32.IsWindow.argtypes = [wintypes.HWND]

PLUGIN_CLASS = "PrestoPluginDspScopeWindow"
COLOR_L = (0x4D, 0xA3, 0xFF)
COLOR_R = (0xFF, 0x9F, 0x45)


def find_runtime(st, name="dsp-scope"):
    for rt in st.get("plugin", {}).get("runtimes", []):
        if rt.get("name") == name:
            return rt
    return None


def parse_tagged(rt, tag):
    out = []
    for ln in (rt or {}).get("stderr", []):
        if not ln.startswith(tag + ":"):
            continue
        parts = ln[len(tag) + 1:].split("|")
        d = {"file": parts[0]}
        for p in parts[1:]:
            k, _, v = p.partition("=")
            d[k] = v
        out.append(d)
    return out


def lines(rt, prefix):
    return [ln for ln in (rt or {}).get("stderr", []) if ln.startswith(prefix)]


def num(s):
    return float(re.sub(r"[A-Za-z%]+$", "", s))


def last_layout(rt):
    rects, scale = {}, 1.0
    for ln in reversed((rt or {}).get("stderr", [])):
        if "ui-layout:" not in ln:
            continue
        for part in ln.split("ui-layout:", 1)[1].split(";"):
            k, _, v = part.partition("=")
            if k == "scale":
                scale = float(v)
            elif "," in v:
                rects[k] = tuple(int(x) for x in v.split(","))
        break
    return rects, scale


def layout_now(app, need=(), timeout=5.0):
    """最新の ui-layout を返す。need の部品が全部出るまで待つ (測定の行は、描き直す前に出るため)。"""
    end = time.time() + timeout
    while True:
        rects = last_layout(find_runtime(app.state()))[0]
        if all(k in rects for k in need) or time.time() > end:
            return rects
        time.sleep(0.1)


def find_plugin_window(tab_hwnd):
    found = []

    def each(h, _):
        buf = ctypes.create_unicode_buffer(128)
        user32.GetClassNameW(h, buf, 128)
        if buf.value == PLUGIN_CLASS:
            found.append(h)
            return False
        return True

    user32.EnumChildWindows(tab_hwnd, WNDENUMPROC(each), 0)
    return found[0] if found else None


def click_rect(app, plug, r, fx=0.5, fy=0.5):
    app.click(plug, r[0] + r[2] * fx, r[1] + r[3] * fy)


def wait_tagged(app, what, tag, pred, timeout=20):
    def cond(st):
        for d in reversed(parse_tagged(find_runtime(st), tag)):
            if pred(d):
                return d
        return False
    return app.wait(what, cond, timeout)


def count_color(w, bgra, x0, y0, x1, y1, rgb, tol=48):
    n = 0
    for y in range(y0, y1):
        row = y * w * 4
        for x in range(x0, x1):
            i = row + x * 4
            if abs(bgra[i + 2] - rgb[0]) <= tol and abs(bgra[i + 1] - rgb[1]) <= tol and abs(bgra[i] - rgb[2]) <= tol:
                n += 1
    return n


exe, work = setup("u36")
c = Checker()

# テスト用の VST3 プラグインのプロジェクトを作る (SDK の写しとプラグインのソースを同じフォルダーへ)
proj = work / "vst3-gain"
proj.mkdir()
fx = ROOT / "tests" / "dsp_fixtures" / "vst3_gain"
shutil.copy2(fx / "project" / "CMakeLists.txt", proj / "CMakeLists.txt")
shutil.copy2(fx / "gain_plugin.cpp", proj / "gain_plugin.cpp")
shutil.copytree(ROOT / "third_party" / "vst3sdk", proj / "vst3sdk")
(proj / ".git").mkdir(exist_ok=True)  # 上のリポジトリの根がプロジェクトに選ばれないように

data_dir = work / "data"
bundled = (exe.parent / "plugins" / "dsp-scope" / "plugin.json").exists()
if not bundled:
    dsp_scope_exe = exe.parent / "dsp_scope.exe"
    if not dsp_scope_exe.exists():
        raise RuntimeError(f"dsp_scope.exe が見つかりません: {dsp_scope_exe}")
    plugin_dir = data_dir / "plugins" / "dsp-scope"
    (plugin_dir / "bin").mkdir(parents=True, exist_ok=True)
    (plugin_dir / "sdk").mkdir(parents=True, exist_ok=True)
    shutil.copy2(dsp_scope_exe, plugin_dir / "bin" / "plugin-dsp-scope.exe")
    shutil.copy2(ROOT / "plugins" / "dsp-scope" / "plugin.json", plugin_dir / "plugin.json")
    shutil.copy2(ROOT / "sdk" / "presto_dsp.h", plugin_dir / "sdk" / "presto_dsp.h")
print("DSP スコープ:", "同梱のもの" if bundled else "ビルド先から写したもの")


def lr_lines(app):
    return parse_tagged(find_runtime(app.state()), "measured-lr")


def run_checks(app):
    s_cfg = app.wait("構成", lambda s: s["build"]["state"] in ("ready", "failed") and s, 180)
    c.ok("vst3-gain の構成に成功", s_cfg["build"]["state"] == "ready", s_cfg["problems"])
    app.command("build.build")
    s_bld = app.wait("ビルド", lambda s: s["build"]["last"] and not s["build"]["building"] and s, 300)
    c.ok("VST3 (gain.vst3) のビルドに成功", s_bld["build"]["last"]["ok"], s_bld["build"]["output"][-400:])

    app.ask("command", id="plugin.dsp-scope.show")
    st1 = app.wait(
        "DSP スコープが起動して VST3 の測定結果が出る",
        lambda st: (rt := find_runtime(st))
        and rt.get("running")
        and rt.get("tab", {}).get("state") == "attached"
        and len(parse_tagged(rt, "measured-lr")) >= 1
        and last_layout(rt)[0].get("slider0")
        and st,
        60,
    )
    rt1 = find_runtime(st1)
    tl = lines(rt1, "targets:")
    c.ok("ターゲットの一覧に、ビルドした VST3 が先頭で出る (インストール済みはその後ろ)",
         bool(tl) and "|built:" in tl[-1] and "gain" in tl[-1].split("|")[1]
         and all(not p.startswith("built:") for p in tl[-1].split("|")[2:]), tl[-1][:120] if tl else tl)
    print("  一覧:", tl[-1].split("|")[0] if tl else "(なし)", "(うちインストール済み", tl[-1].count("|installed:") if tl else 0, "件)")
    lr = lr_lines(app)[-1]
    c.ok("VST3 として読めた (abi=3、2 入力 2 出力、遅延 0)",
         lr["file"].lower() == "gain.vst3" and lr["abi"] == "3" and lr["in"] == "2" and lr["out"] == "2" and lr["latency"] == "0", lr)
    c.ok("パラメーターが 2 つ (ゲイン、R の遅延)。ゲインの既定は 0.5 (0 dB)", lr["params"].count(":") == 2 and lr["params"].startswith("0:0.500"), lr["params"])
    c.ok("ゲイン 0 dB で 1 kHz が 0 dB (L と R)", abs(num(lr["1000Hz_L"])) < 0.1 and abs(num(lr["1000Hz_R"])) < 0.1, lr)

    time.sleep(0.4)
    plug = find_plugin_window(rt1["tab"]["tabHwnd"])
    c.ok("プラグインのウィンドウが見つかる", plug is not None)
    rects = layout_now(app, ("slider0", "slider1", "editor0", "pane0"))
    c.ok("パラメーターのスライダー 2 本と「プラグインの画面を開く」ボタンの配置が出る",
         all(k in rects for k in ("slider0", "slider1", "editor0")), sorted(rects))
    app.shot("dsp_scope_vst3_0db")

    # ゲインのスライダーを 37.5% (= -6 dB) へ
    before = len(lr_lines(app))
    click_rect(app, plug, rects["slider0"], 0.375)
    d = app.wait("スライダーで測り直される", lambda st: len(parse_tagged(find_runtime(st), "measured-lr")) > before and parse_tagged(find_runtime(st), "measured-lr")[-1], 20)
    c.ok("ゲイン -6 dB で 1 kHz が -6 dB", abs(num(d["1000Hz_L"]) + 6.0) < 0.3, d)
    # R の遅延を入れる
    before = len(lr_lines(app))
    click_rect(app, plug, rects["slider1"], 0.95)  # 段階が 1 つだけのパラメーターなので、右半分ならオン
    d = app.wait("R の遅延で測り直される", lambda st: len(parse_tagged(find_runtime(st), "measured-lr")) > before and parse_tagged(find_runtime(st), "measured-lr")[-1], 20)
    c.ok("R が 1 サンプル遅れる (L と R の時間差が 1/48 ms)", abs(num(d["dtime"]) - 1.0 / 48.0) < 0.003, d)
    time.sleep(0.5)
    app.shot("dsp_scope_vst3_delay")

    # グラフが描けている (L と R の線)
    w, h, bgra = capture(app.hwnd)
    main_rc, sub_rc = wintypes.RECT(), wintypes.RECT()
    user32.GetWindowRect(app.hwnd, ctypes.byref(main_rc))
    user32.GetWindowRect(plug, ctypes.byref(sub_rc))
    ox, oy = sub_rc.left - main_rc.left, sub_rc.top - main_rc.top
    rects = layout_now(app, ("pane0",))
    p0 = rects["pane0"]
    n = count_color(w, bgra, ox + p0[0], oy + p0[1], ox + p0[0] + p0[2], oy + p0[1] + p0[3], COLOR_L) + \
        count_color(w, bgra, ox + p0[0], oy + p0[1], ox + p0[0] + p0[2], oy + p0[1] + p0[3], COLOR_R)
    c.ok("振幅のグラフに L か R の線が描かれている", n > 80, n)

    # プラグインの画面: 開く → クリックで performEdit → 欄と測定に反映 → 閉じる
    rects = layout_now(app, ("editor0",))
    click_rect(app, plug, rects["editor0"])
    app.wait("プラグインの画面が開く", lambda st: any(ln.startswith(("editor-opened:", "editor-error:")) for ln in find_runtime(st).get("stderr", [])) and st, 20)
    rt = find_runtime(app.state())
    opened = lines(rt, "editor-opened:")
    c.ok("プラグインの画面 (IPlugView) がウィンドウとして開く", bool(opened), lines(rt, "editor-error:"))
    if opened:
        ed = int(opened[-1].split("hwnd=")[1])
        time.sleep(0.5)
        app.shot("dsp_scope_vst3_editor", ed)
        kids = []
        user32.EnumChildWindows(ed, WNDENUMPROC(lambda h, _: kids.append(h) or True), 0)
        c.ok("プラグインの画面のウィンドウの中に、プラグインの子ウィンドウがある", len(kids) >= 1, kids)
        before = len(lr_lines(app))
        if kids:
            app.click(kids[0], 20, 20)  # プラグインの画面のクリック: ゲインを -12 dB にして performEdit する
        d = app.wait("プラグインの画面で動かすと測り直される", lambda st: len(parse_tagged(find_runtime(st), "measured-lr")) > before and parse_tagged(find_runtime(st), "measured-lr")[-1], 20)
        c.ok("画面での変更 (-12 dB) が測定に反映される", abs(num(d["1000Hz_L"]) + 12.0) < 0.3, d)
        c.ok("画面での変更が右のパラメーターの欄の値になる", d["params"].startswith("0:0.250"), d["params"])
        c.ok("通知 (IComponentHandler::performEdit) が届いた", any(ln.startswith("editor-edit:0=0.25") for ln in find_runtime(app.state()).get("stderr", [])))
        time.sleep(0.4)
        app.shot("dsp_scope_vst3_after_edit")
        # 右のスライダーで動かすと、プラグインの画面にも渡る (落ちずに測り直される)
        rects = layout_now(app, ("slider0",))
        before = len(lr_lines(app))
        click_rect(app, plug, rects["slider0"], 0.5)
        d = app.wait("スライダーでも測り直される", lambda st: len(parse_tagged(find_runtime(st), "measured-lr")) > before and parse_tagged(find_runtime(st), "measured-lr")[-1], 20)
        c.ok("スライダー 50% で 1 kHz が 0 dB に戻る", abs(num(d["1000Hz_L"])) < 0.3, d)
        # 閉じる (ウィンドウの × と同じ WM_CLOSE)
        app.post(0x0010, 0, 0, ed)
        app.wait("プラグインの画面が閉じる", lambda st: any(ln == "editor-closed" for ln in find_runtime(st).get("stderr", [])) and st, 10)
        c.ok("プラグインの画面のウィンドウが消える", not user32.IsWindow(ed))

    # 起動チェック
    rects = layout_now(app)
    click_rect(app, plug, rects["tab6"])
    rects = layout_now(app, ("healthstart0", "healthlist0"))
    click_rect(app, plug, rects["healthstart0"])
    hl = wait_tagged(app, "起動チェックで health の行が出る", "health", lambda d: True, 90)
    c.ok("VST3 で起動チェックの不合格が 0 件 (9 項目)",
         int(hl.get("fail", -1)) == 0 and all(k in hl for k in ("load", "create", "block", "silence", "hot", "reset", "latency", "channels", "params")), hl)
    time.sleep(0.5)
    app.shot("dsp_scope_vst3_health")


with App(exe, data_dir, proj, shots=work, extra_env={"PRESTOIDE_PLUGIN_TEST": "1"}) as app:
    c.step("dsp_scope_vst3", lambda: run_checks(app))
c.finish()
