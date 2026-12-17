"""U28: DSP スコープ プラグイン (DLL ビルド、自動検出と測定、L と R、パラメーター、グラフ描画、再ビルド時の自動再測定)。
python tests/gui/check_u28.py --dir build-dev

画面の操作は、プラグインのウィンドウへの PostMessage だけ (SendInput、マウス移動、前面化はしない)。
ボタンやスライダーの位置は、PRESTOIDE_PLUGIN_TEST=1 のときに stderr へ出る ui-layout の行から読む。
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

PLUGIN_CLASS = "PrestoPluginDspScopeWindow"
MEASURED_RE = re.compile(r"measured:([^|]+)\|1000Hz=([-+]?\d+(?:\.\d+)?)dB\|nan=(\d+)")
# 色 (render.h の col::left / col::right)
COLOR_L = (0x4D, 0xA3, 0xFF)
COLOR_R = (0xFF, 0x9F, 0x45)
COLOR_MID = (0x5C, 0xD6, 0xA9)  # ゴニオメーターの線 (col::mid)


def find_runtime(st, name="dsp-scope"):
    for rt in st.get("plugin", {}).get("runtimes", []):
        if rt.get("name") == name:
            return rt
    return None


def parse_measured_lines(rt):
    if not rt:
        return []
    found = []
    for ln in rt.get("stderr", []):
        m = MEASURED_RE.search(ln)
        if m:
            found.append((m.group(1), float(m.group(2)), int(m.group(3))))
    return found


def parse_lr_lines(rt):
    """measured-lr 行を {キー: 値} の辞書の列にする。"""
    out = []
    if not rt:
        return out
    for ln in rt.get("stderr", []):
        if "measured-lr:" not in ln:
            continue
        body = ln.split("measured-lr:", 1)[1]
        parts = body.split("|")
        d = {"file": parts[0]}
        for p in parts[1:]:
            k, _, v = p.partition("=")
            d[k] = v
        out.append(d)
    return out


def parse_tagged(rt, tag):
    """"<tag>:<file>|k=v|..." の行を辞書の列にする (harmonic、imd、scope)。"""
    out = []
    if not rt:
        return out
    for ln in rt.get("stderr", []):
        if not ln.startswith(tag + ":"):
            continue
        parts = ln[len(tag) + 1:].split("|")
        d = {"file": parts[0]}
        for p in parts[1:]:
            k, _, v = p.partition("=")
            d[k] = v
        out.append(d)
    return out


def num(s):
    return float(re.sub(r"[A-Za-z]+$", "", s))


def last_layout(rt):
    """最後の ui-layout の行から {名前: (x, y, w, h)} と scale を返す。"""
    rects, scale = {}, 1.0
    for ln in reversed(rt.get("stderr", []) if rt else []):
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


def lparam(x, y):
    return (int(y) << 16) | (int(x) & 0xFFFF)


def pixel_stats(app, plugin_hwnd, region=None):
    """プラグインのウィンドウを撮り、(幅, 高さ, bgra) とそのウィンドウの左上 (撮った絵の中の位置) を返す。"""
    main_rc, sub_rc = wintypes.RECT(), wintypes.RECT()
    user32.GetWindowRect(app.hwnd, ctypes.byref(main_rc))
    user32.GetWindowRect(plugin_hwnd, ctypes.byref(sub_rc))
    w, h, bgra = capture(app.hwnd)
    return w, h, bgra, sub_rc.left - main_rc.left, sub_rc.top - main_rc.top, sub_rc.right - sub_rc.left, sub_rc.bottom - sub_rc.top


def count_color(w, bgra, x0, y0, x1, y1, rgb, tol=48):
    n = 0
    for y in range(y0, y1):
        row = y * w * 4
        for x in range(x0, x1):
            i = row + x * 4
            if (abs(bgra[i + 2] - rgb[0]) <= tol and abs(bgra[i + 1] - rgb[1]) <= tol
                    and abs(bgra[i] - rgb[2]) <= tol):
                n += 1
    return n


def mean_luma(w, bgra, x0, y0, x1, y1, step=3):
    total, cnt = 0, 0
    for y in range(y0, y1, step):
        row = y * w * 4
        for x in range(x0, x1, step):
            i = row + x * 4
            total += (bgra[i + 2] * 299 + bgra[i + 1] * 587 + bgra[i] * 114) // 1000
            cnt += 1
    return total / max(1, cnt)


exe, work = setup("u28")
c = Checker()

# samples/dsp-biquad を一時フォルダーへ複製し、presto_dsp.h も同じフォルダーへ写す
proj = work / "dsp-biquad"
shutil.copytree(ROOT / "samples" / "dsp-biquad", proj)
shutil.copy2(ROOT / "sdk" / "presto_dsp.h", proj / "presto_dsp.h")
# 空の .git を置かないと上のリポジトリの根がプロジェクトとして選ばれてしまう
(proj / ".git").mkdir(exist_ok=True)

data_dir = work / "data"

# インストールしたもの (exe の隣に同梱の plugins\dsp-scope がある) は、同梱のものをそのまま使う。
# ビルド先で試すときは、ビルドされた dsp_scope.exe と plugin.json を data_dir/plugins/dsp-scope/ に配置する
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


def run_checks(app):
    # 1. CMake 構成の完了を待つ
    s_cfg = app.wait("構成", lambda s: s["build"]["state"] in ("ready", "failed") and s, 120)
    c.ok("dsp-biquad の構成に成功", s_cfg["build"]["state"] == "ready", s_cfg["problems"])

    # 2. 初回ビルド (1 kHz)
    app.command("build.build")
    s_bld = app.wait("初回ビルド", lambda s: s["build"]["last"] and not s["build"]["building"] and s, 120)
    c.ok("dsp_biquad のビルドに成功", s_bld["build"]["last"]["ok"], s_bld["build"]["output"][-300:])

    # 3. plugin.dsp-scope.show を実行して埋め込みと測定を待つ
    app.ask("command", id="plugin.dsp-scope.show")
    st1 = app.wait(
        "DSP スコープが起動して 1 kHz の測定結果が出る",
        lambda st: (rt := find_runtime(st, "dsp-scope"))
        and rt.get("running")
        and rt.get("tab", {}).get("state") == "attached"
        and len(parse_measured_lines(rt)) >= 1
        and len(parse_lr_lines(rt)) >= 1
        and last_layout(rt)[0].get("slider0")
        and st,
        20,
    )
    rt1 = find_runtime(st1, "dsp-scope")
    measured1 = parse_measured_lines(rt1)
    dll_name1, db1k_1, nan1 = measured1[-1]
    c.ok("1 kHz の測定結果 (L→L) が -3.01 ± 0.2 dB",
         dll_name1.lower() == "dsp_biquad.dll" and abs(db1k_1 - (-3.01)) <= 0.2 and nan1 == 0,
         {"dll": dll_name1, "1000Hz_dB": db1k_1, "nan": nan1})

    # 3b. L と R の別の値、ABI 2、パラメーター
    lr1 = parse_lr_lines(rt1)[-1]
    l1, r1 = num(lr1["1000Hz_L"]), num(lr1["1000Hz_R"])
    c.ok("ABI 2、2 入力 2 出力として読めた",
         lr1["abi"] == "2" and lr1["in"] == "2" and lr1["out"] == "2", lr1)
    c.ok("L と R が違う値になる (R は周波数ずれとクロスフィードで違う)", abs(l1 - r1) > 0.3, {"L": l1, "R": r1})
    c.ok("パラメーター 6 つが読めた (ドライブを含む)", lr1["params"].count(":") == 6 and "freq:1000" in lr1["params"], lr1["params"])
    c.ok("L→R の漏れが出る (クロスフィード 20%)", num(lr1["LtoR"]) < -10 and num(lr1["RtoL"]) < -10,
         {"LtoR": lr1["LtoR"], "RtoL": lr1["RtoL"]})

    # 描画が反映されるのを少し待ってスクリーンショットと画素チェック
    time.sleep(0.4)
    app.shot("dsp_scope_1khz")
    tab_hwnd = rt1["tab"]["tabHwnd"]
    plug = find_plugin_window(tab_hwnd)
    c.ok("プラグインのウィンドウが見つかる", plug is not None, hex(tab_hwnd))
    w, h, bgra, ox, oy, pw, ph = pixel_stats(app, plug)
    rects, scale = last_layout(rt1)
    pane0 = rects.get("pane0")
    c.ok("グラフ (pane0) の配置が出ている", pane0 is not None and pane0[2] > 100 and pane0[3] > 60, rects)
    n_l = count_color(w, bgra, ox + pane0[0], oy + pane0[1], ox + pane0[0] + pane0[2], oy + pane0[1] + pane0[3], COLOR_L)
    n_r = count_color(w, bgra, ox + pane0[0], oy + pane0[1], ox + pane0[0] + pane0[2], oy + pane0[1] + pane0[3], COLOR_R)
    c.ok("L (青) と R (橙) の 2 色の線がグラフにある", n_l > 80 and n_r > 80, {"L": n_l, "R": n_r})
    # 暗い部品: タブとツールバーの帯 (上から 100px ほど)、右のパラメーターの欄
    luma_top = mean_luma(w, bgra, ox + 2, oy + 2, ox + pw - 2, oy + int(70 * scale))
    slider0 = rects["slider0"]
    luma_params = mean_luma(w, bgra, ox + slider0[0], oy + slider0[1] - 10, ox + slider0[0] + slider0[2], oy + slider0[1] + 20)
    c.ok("上部の部品とパラメーターの欄が暗い色", luma_top < 90 and luma_params < 90,
         {"top": round(luma_top), "params": round(luma_params)})
    c.ok("DPI の拡大率が 1 以上で出ている", scale >= 1.0, scale)

    # 4. biquad.cpp のカットオフ周波数を 2 kHz に書き換えて再ビルド → 自動再測定 (前回のビルドが薄く重なる)
    prev_count = len(measured1)
    biquad_cpp = proj / "biquad.cpp"
    src_text = biquad_cpp.read_text("utf-8")
    if "1000.0" not in src_text:
        raise RuntimeError("biquad.cpp に 1000.0 が見つかりません")
    time.sleep(0.05)
    biquad_cpp.write_text(src_text.replace("1000.0", "2000.0", 1), "utf-8", newline="\n")

    app.command("build.build")
    st2 = app.wait(
        "2 kHz への変更ビルド後に自動で測り直される",
        lambda st: (rt := find_runtime(st, "dsp-scope"))
        and len(parse_measured_lines(rt)) > prev_count
        and st,
        120,
    )
    rt2 = find_runtime(st2, "dsp-scope")
    measured2 = parse_measured_lines(rt2)
    dll_name2, db1k_2, nan2 = measured2[-1]
    time.sleep(0.4)
    app.shot("dsp_scope_2khz")
    c.ok("2 kHz 変更後の 1000Hz (L→L) が -1 dB より大きい",
         dll_name2.lower() == "dsp_biquad.dll" and db1k_2 > -1.0 and nan2 == 0,
         {"dll": dll_name2, "1000Hz_dB": db1k_2, "nan": nan2})

    # 5. パラメーターのスライダーを動かすと、裏で測り直される (周波数を上げる)
    rects, scale = last_layout(rt2)
    s0 = rects["slider0"]
    before = len(parse_lr_lines(rt2))
    app.click(plug, s0[0] + s0[2] * 0.25, s0[1] + s0[3] // 2)  # 対数目盛りの 25% (約 112 Hz)
    st3 = app.wait(
        "スライダー操作で測り直される",
        lambda st: (rt := find_runtime(st, "dsp-scope")) and len(parse_lr_lines(rt)) > before and st,
        20,
    )
    lr3 = parse_lr_lines(find_runtime(st3, "dsp-scope"))[-1]
    l3 = num(lr3["1000Hz_L"])
    # 約 112 Hz のローパスなので、1 kHz は大きく落ちる
    c.ok("周波数を下げると 1 kHz の L が下がる (測り直された)", l3 < -15.0 and lr3["params"].startswith("freq:"),
         {"L": l3, "params": lr3["params"]})
    time.sleep(0.4)
    app.shot("dsp_scope_param_changed")

    # 5b. 2 つ目のパラメーター (Q) でも測り直される
    before = len(parse_lr_lines(find_runtime(app.state(), "dsp-scope")))
    s1 = rects["slider1"]
    app.click(plug, s1[0] + s1[2] * 0.9, s1[1] + s1[3] // 2)
    st4 = app.wait(
        "Q のスライダー操作でも測り直される",
        lambda st: (rt := find_runtime(st, "dsp-scope")) and len(parse_lr_lines(rt)) > before and st,
        20,
    )
    lr4 = parse_lr_lines(find_runtime(st4, "dsp-scope"))[-1]
    c.ok("Q の値が params に反映される", "q:" in lr4["params"] and "q:0.707" not in lr4["params"], lr4["params"])

    # 6. 画面の切り替え: グラフを「すべて」(2×2 の並べ表示) に、ホバーで値を出す
    time.sleep(0.2)
    rects, scale = last_layout(find_runtime(app.state(), "dsp-scope"))
    g5 = rects["graph5"]
    app.click(plug, g5[0] + g5[2] // 2, g5[1] + g5[3] // 2)
    time.sleep(0.5)
    rects, scale = last_layout(find_runtime(app.state(), "dsp-scope"))
    c.ok("「すべて」で 4 つのグラフが並ぶ", all(f"pane{i}" in rects for i in range(4)), sorted(rects))
    p0 = rects["pane0"]
    user32.PostMessageW(plug, 0x0200, 0, lparam(p0[0] + p0[2] * 0.6, p0[1] + p0[3] * 0.4))  # WM_MOUSEMOVE
    time.sleep(0.5)
    app.shot("dsp_scope_all_hover")

    # 7. タブは画面から押せる。線形に戻して、「既定値に戻す」で測り直される
    t0 = rects["tab0"]
    app.click(plug, t0[0] + t0[2] // 2, t0[1] + t0[3] // 2)
    time.sleep(0.3)
    # 「既定値に戻す」で、パラメーターが戻って測り直される
    d0 = rects["defaults0"]
    before = len(parse_lr_lines(find_runtime(app.state(), "dsp-scope")))
    app.click(plug, d0[0] + d0[2] // 2, d0[1] + d0[3] // 2)
    st5 = app.wait(
        "既定値に戻すと測り直される",
        lambda st: (rt := find_runtime(st, "dsp-scope")) and len(parse_lr_lines(rt)) > before and st,
        20,
    )
    lr5 = parse_lr_lines(find_runtime(st5, "dsp-scope"))[-1]
    c.ok("既定値に戻すと周波数が 2000 (再ビルド後の既定) になる", "freq:2000" in lr5["params"], lr5["params"])
    time.sleep(0.4)
    app.shot("dsp_scope_defaults")

    run_stimulus_modes(app, plug)


def click_rect(app, plug, r, fx=0.5, fy=0.5):
    app.click(plug, r[0] + r[2] * fx, r[1] + r[3] * fy)


def scroll_params(app, plug, clicks):
    """右のパラメーターの欄をホイールで動かす (clicks が正なら下へ)。ウィンドウへの PostMessage だけ。"""
    rects = layout_now(app)
    s0 = rects["slider0"]
    main_rc = wintypes.RECT()
    user32.GetWindowRect(plug, ctypes.byref(main_rc))
    sx, sy = main_rc.left + s0[0] + s0[2] // 2, main_rc.top + s0[1]
    delta = (-120 * clicks) & 0xFFFF
    app.post(0x020A, delta << 16, lparam(sx, sy), plug)  # WM_MOUSEWHEEL
    time.sleep(0.4)


def layout_now(app, need=(), timeout=5.0):
    """最新の ui-layout を返す。need の部品が全部出るまで待つ (測定の行は、描き直す前に出るため)。"""
    end = time.time() + timeout
    while True:
        rects = last_layout(find_runtime(app.state(), "dsp-scope"))[0]
        if all(k in rects for k in need) or time.time() > end:
            return rects
        time.sleep(0.1)


def wait_tagged(app, what, tag, pred, timeout=20):
    """tag の行のうち、pred を満たすものが出るのを待って、その行 (辞書) を返す。"""
    def cond(st):
        rt = find_runtime(st, "dsp-scope")
        for d in reversed(parse_tagged(rt, tag)):
            if pred(d):
                return d
        return False
    return app.wait(what, cond, timeout)


def run_stimulus_modes(app, plug):
    # 8. 高調波: 周波数とレベルのスライダー、掃引、ドライブで歪ませる
    rects = layout_now(app)
    click_rect(app, plug, rects["tab1"])
    d0 = wait_tagged(app, "高調波のタブで harmonic の行が出る", "harmonic", lambda d: True)
    c.ok("素通し (ドライブ 0) の THD がほぼ 0 (L と R)",
         num(d0["thd_L"].rstrip("%")) < 0.001 and num(d0["thd_R"].rstrip("%")) < 0.001, d0)
    c.ok("基本波の周波数とレベルが出る", abs(num(d0["freq"]) - 1000.0) < 3.0 and abs(num(d0["level"]) + 6.0) < 0.05, d0)
    time.sleep(0.4)
    rects = layout_now(app, ("tslider0", "tslider1", "sweep0", "pane0"))
    c.ok("高調波の部品の配置が出る (周波数とレベル、掃引、スペクトル)",
         all(k in rects for k in ("tslider0", "tslider1", "sweep0", "pane0")), sorted(rects))
    app.shot("dsp_scope_harmonic_clean")

    # ドライブを上げる (右のパラメーターの欄でも、今のタブの測定がやり直される)。欄はウィンドウが低いと収まらないので、ホイールで下へ
    scroll_params(app, plug, 8)
    rects = layout_now(app)
    c.ok("パラメーターの欄をスクロールすると 6 つ目のスライダーが出る", "slider5" in rects, sorted(rects))
    click_rect(app, plug, rects["slider5"], 0.5)
    d1 = wait_tagged(app, "ドライブを上げると THD が増える", "harmonic", lambda d: num(d["thd_L"].rstrip("%")) > 1.0, 20)
    c.ok("tanh は奇数次: 3 次が 2 次より 20 dB 以上大きい", num(d1["h3_L"]) > num(d1["h2_L"]) + 20.0, d1)
    c.ok("L と R の THD が両方出る", num(d1["thd_R"].rstrip("%")) > 1.0, d1)

    # 周波数のスライダー (対数目盛りの 25% は約 112 Hz)
    rects = layout_now(app)
    click_rect(app, plug, rects["tslider0"], 0.25)
    d2 = wait_tagged(app, "周波数のスライダーで測り直される", "harmonic", lambda d: 100.0 < num(d["freq"]) < 125.0, 20)
    c.ok("周波数が約 112 Hz で、歪んでいる", num(d2["thd_L"].rstrip("%")) > 1.0, d2)
    # レベルのスライダー (50% は -40 dBFS)。小さい信号では tanh がほぼ線形なので THD が下がる
    rects = layout_now(app)
    click_rect(app, plug, rects["tslider1"], 0.5)
    d3 = wait_tagged(app, "レベルのスライダーで測り直される", "harmonic", lambda d: abs(num(d["level"]) + 40.0) < 0.3, 20)
    c.ok("レベルを下げると THD が下がる", num(d3["thd_L"].rstrip("%")) < num(d2["thd_L"].rstrip("%")) * 0.5, {"before": d2["thd_L"], "after": d3["thd_L"]})

    # 自動で掃引する: 押すと周波数が動き続け、もう一度押すと止まる
    rects = layout_now(app)
    click_rect(app, plug, rects["sweep0"])
    seen = set()

    def swept(st):
        rt = find_runtime(st, "dsp-scope")
        for d in parse_tagged(rt, "harmonic"):
            seen.add(round(num(d["freq"])))
        return len(seen) >= 8 and st
    app.wait("掃引で周波数が動き続ける", swept, 20)
    c.ok("掃引中に異なる周波数で測られた", len(seen) >= 8, sorted(seen))
    rects = layout_now(app)
    click_rect(app, plug, rects["sweep0"])
    time.sleep(0.8)
    rt = find_runtime(app.state(), "dsp-scope")
    last_a = parse_tagged(rt, "harmonic")[-1]["freq"]
    time.sleep(1.0)
    rt = find_runtime(app.state(), "dsp-scope")
    last_b = parse_tagged(rt, "harmonic")[-1]["freq"]
    c.ok("もう一度押すと掃引が止まる", last_a == last_b, (last_a, last_b))

    # 見やすい値に戻して画像を残す (周波数 約 630 Hz、レベル 約 -16 dBFS)
    rects = layout_now(app)
    click_rect(app, plug, rects["tslider0"], 0.5)
    rects = layout_now(app)
    click_rect(app, plug, rects["tslider1"], 0.8)
    wait_tagged(app, "630 Hz、-16 dBFS で測り直される", "harmonic",
                lambda d: 600.0 < num(d["freq"]) < 660.0 and abs(num(d["level"]) + 16.0) < 0.3, 20)
    time.sleep(0.5)
    app.shot("dsp_scope_harmonic")
    rects = layout_now(app)
    p0 = rects["pane0"]
    user32.PostMessageW(plug, 0x0200, 0, lparam(p0[0] + p0[2] * 0.45, p0[1] + p0[3] * 0.4))  # WM_MOUSEMOVE
    time.sleep(0.5)
    app.shot("dsp_scope_harmonic_hover")
    w, h, bgra, ox, oy, pw, ph = pixel_stats(app, plug)
    n_l = count_color(w, bgra, ox + p0[0], oy + p0[1], ox + p0[0] + p0[2], oy + p0[1] + p0[3], COLOR_L)
    n_r = count_color(w, bgra, ox + p0[0], oy + p0[1], ox + p0[0] + p0[2], oy + p0[1] + p0[3], COLOR_R)
    c.ok("高調波のスペクトルに L (青) と R (橙) の線がある", n_l > 15 and n_r > 30, {"L": n_l, "R": n_r})

    # 9. IMD: SMPTE と CCIF
    rects = layout_now(app)
    click_rect(app, plug, rects["tab2"])
    i0 = wait_tagged(app, "IMD のタブで imd の行が出る", "imd", lambda d: d["kind"] == "SMPTE", 20)
    c.ok("SMPTE の IMD が出る (ドライブ 5 で歪んでいる)", num(i0["imd_L"].rstrip("%")) > 0.1 and abs(num(i0["f2"]) - 7000.0) < 3.0, i0)
    time.sleep(0.4)
    rects = layout_now(app, ("imdkind0", "imdkind1", "tslider2", "pane0"))
    c.ok("IMD の部品の配置が出る (種別、レベル、スペクトル)", all(k in rects for k in ("imdkind0", "imdkind1", "tslider2", "pane0")), sorted(rects))
    app.shot("dsp_scope_imd_smpte")
    click_rect(app, plug, rects["imdkind1"])
    i1 = wait_tagged(app, "CCIF に切り替えると測り直される", "imd", lambda d: d["kind"] == "CCIF", 20)
    c.ok("CCIF (19 kHz + 20 kHz) の IMD が出る", abs(num(i1["f1"]) - 19000.0) < 5.0 and num(i1["imd_L"].rstrip("%")) > 0.0, i1)
    time.sleep(0.5)
    app.shot("dsp_scope_imd_ccif")

    # 10. オシロスコープ: 波形、ゴニオメーター、相関メーター
    rects = layout_now(app)
    click_rect(app, plug, rects["tab4"])
    s0 = wait_tagged(app, "オシロスコープのタブで scope の行が出る", "scope", lambda d: d["wave"] == "sine", 20)
    corr0 = num(s0["corr"])
    c.ok("相関が 0.5〜1 (R は周波数がずれ、クロスフィードがある)", 0.5 < corr0 <= 1.0, s0)
    time.sleep(0.5)
    rects = layout_now(app, ("pane0", "pane1", "gonio0", "corr0", "wave0", "wave3", "tslider3", "tslider4", "tslider5"))
    c.ok("オシロスコープの部品の配置が出る (波形 2 つ、ゴニオメーター、相関、種類、スライダー)",
         all(k in rects for k in ("pane0", "pane1", "gonio0", "corr0", "wave0", "wave3", "tslider3", "tslider4", "tslider5")), sorted(rects))
    c.ok("オシロスコープの「周期数」が 3 段目に回らない", abs(rects["tslider5"][1] - rects["tslider3"][1]) <= 4,
         (rects["tslider3"], rects["tslider5"]))
    g = rects["gonio0"]
    c.ok("ゴニオメーターが正方形", abs(g[2] - g[3]) <= 2, g)
    app.shot("dsp_scope_scope_sine")
    w, h, bgra, ox, oy, pw, ph = pixel_stats(app, plug)
    n_mid = count_color(w, bgra, ox + g[0], oy + g[1], ox + g[0] + g[2], oy + g[1] + g[3], COLOR_MID)
    c.ok("ゴニオメーターに Mid/Side の線 (緑) が描かれる", n_mid > 40, n_mid)
    p0 = rects["pane0"]
    n_l = count_color(w, bgra, ox + p0[0], oy + p0[1], ox + p0[0] + p0[2], oy + p0[1] + p0[3], COLOR_L)
    n_r = count_color(w, bgra, ox + p0[0], oy + p0[1], ox + p0[0] + p0[2], oy + p0[1] + p0[3], COLOR_R)
    c.ok("入力の波形に L (青) と R (橙) の線がある (同じ波形では R が上に重なる)", n_l + n_r > 100 and n_r > 30, {"L": n_l, "R": n_r})
    click_rect(app, plug, rects["wave1"])
    s1 = wait_tagged(app, "矩形に切り替えると測り直される", "scope", lambda d: d["wave"] == "square", 20)
    c.ok("矩形でも相関が出る", 0.0 < num(s1["corr"]) <= 1.0, s1)
    rects = layout_now(app)
    click_rect(app, plug, rects["tslider5"], 0.0)  # 周期数 1
    wait_tagged(app, "周期数を 1 にすると測り直される", "scope", lambda d: d["cycles"] == "1", 20)
    time.sleep(0.5)
    app.shot("dsp_scope_scope_square")
    rects = layout_now(app)
    click_rect(app, plug, rects["wave3"])
    wait_tagged(app, "ノイズに切り替えると測り直される", "scope", lambda d: d["wave"] == "noise", 20)
    time.sleep(0.5)
    app.shot("dsp_scope_scope_noise")

    # 11. Hammerstein: 1〜5 次の周波数特性、ドライブを上げると 3 次が上がる
    rects = layout_now(app)
    click_rect(app, plug, rects["tab3"])
    hm0 = wait_tagged(app, "Hammerstein のタブで hammerstein の行が出る", "hammerstein", lambda d: True, 20)
    rects = layout_now(app, ("tslider6", "hammorder2", "hammorder5", "hammch0", "hammch1", "pane0"))
    c.ok("Hammerstein の部品の配置が出る (レベル、次数、L/R、グラフ)",
         all(k in rects for k in ("tslider6", "hammorder2", "hammorder5", "hammch0", "hammch1", "pane0")), sorted(rects))
    # ドライブを 0 にすると 3 次が下がり、ドライブを上げると 3 次が上がる
    click_rect(app, plug, rects["slider5"], 0.0)
    hm_clean = wait_tagged(app, "ドライブ 0 で 3 次が下がる", "hammerstein", lambda d: num(d["o3_L"]) < -60.0, 20)
    click_rect(app, plug, rects["slider5"], 0.5)
    hm_drive = wait_tagged(app, "ドライブを上げると 3 次が上がる", "hammerstein", lambda d: num(d["o3_L"]) > num(hm_clean["o3_L"]) + 20.0, 20)
    c.ok("Hammerstein で 1 次が通り、3 次が立つ", num(hm_drive["o1_L"]) > -10.0 and num(hm_drive["o3_L"]) > -45.0, hm_drive)
    # プログレッシブ: 先に短いスイープ (quick) が出て、あとから長いスイープ (refined) に置き換わる
    rt = find_runtime(app.state(), "dsp-scope")
    c.ok("Hammerstein の短いスイープの結果が先に出る", any(d.get("pass") == "quick" for d in parse_tagged(rt, "hammerstein")),
         [d.get("pass") for d in parse_tagged(rt, "hammerstein")][-6:])
    wait_tagged(app, "長いスイープの結果に置き換わる", "hammerstein",
                lambda d: d.get("pass") == "refined" and d["sweep"] == "524288", 30)
    # 同じ測定の短い結果 (直前の quick の行) と比べる
    lines = parse_tagged(find_runtime(app.state(), "dsp-scope"), "hammerstein")
    pairs = [(lines[i - 1], lines[i]) for i in range(1, len(lines))
             if lines[i].get("pass") == "refined" and lines[i - 1].get("pass") == "quick"]
    c.ok("短い結果と長い結果の組がある", bool(pairs), [d.get("pass") for d in lines])
    if pairs:
        q, f = pairs[-1]
        c.ok("長いスイープでも 1 次と 3 次は同じ大きさ (±1 dB)",
             abs(num(f["o3_L"]) - num(q["o3_L"])) < 1.0 and abs(num(f["o1_L"]) - num(q["o1_L"])) < 1.0,
             {"quick": (q["o1_L"], q["o3_L"]), "refined": (f["o1_L"], f["o3_L"])})
    time.sleep(0.5)
    app.shot("dsp_scope_hammerstein")

    # 12. ダイナミクス: 静特性と時間の応答
    rects = layout_now(app)
    click_rect(app, plug, rects["tab5"])
    dy0 = wait_tagged(app, "ダイナミクスのタブで dynamics の行が出る", "dynamics", lambda d: True, 20)
    c.ok("ダイナミクスの傾き (slope_L) が出る", dy0["slope_L"] != "nan" and 0.1 < num(dy0["slope_L"]) < 1.2, dy0)
    rects = layout_now(app, ("pane0",))
    c.ok("ダイナミクスの時間応答グラフが出る", "pane0" in rects, sorted(rects))
    time.sleep(0.5)
    app.shot("dsp_scope_dynamics")

    # 13. 起動チェック: タブを開き、「チェックを始める」ボタンで health の行が出て不合格が 0 件
    rects = layout_now(app)
    click_rect(app, plug, rects["tab6"])
    rects = layout_now(app, ("healthstart0", "healthlist0"))
    c.ok("起動チェックの「チェックを始める」ボタンと一覧が出る",
         "healthstart0" in rects and "healthlist0" in rects, sorted(rects))
    click_rect(app, plug, rects["healthstart0"])
    hl = wait_tagged(app, "起動チェックで health の行が出る", "health", lambda d: True, 20)
    c.ok("見本 dsp-biquad で不合格が 0 件",
         int(hl.get("fail", -1)) == 0 and int(hl.get("pass", 0)) >= 6
         and all(k in hl for k in ("load", "create", "block", "silence", "hot", "reset", "latency", "channels", "params")),
         hl)
    time.sleep(0.5)
    app.shot("dsp_scope_health")


with App(exe, data_dir, proj, shots=work, extra_env={"PRESTOIDE_PLUGIN_TEST": "1"}) as app:
    c.step("dsp_scope", lambda: run_checks(app))
c.finish()
