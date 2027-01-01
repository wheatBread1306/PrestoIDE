"""画面テストの共通部品 (標準ライブラリだけ)。

自分が起動した PrestoIDE.exe だけを PID で扱う。マウスの実移動と SendInput は使わない。
中の状態は、環境変数 CPP_EDITOR_TEST=1 のときだけ有効な WM_COPYDATA で読む:
  送る: dwData = 0x43505045、lpData = JSON (UTF-8)。{"op": "state"} など
  返る: 受け付けたら 1。答えは CPP_EDITOR_DATA/test-reply.json に書かれている
"""
import argparse
import ctypes
import json
import os
import shutil
import struct
import subprocess
import sys
import time
import zlib
from ctypes import wintypes
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WINDOW_CLASS = "CppEditorMain"
COPYDATA_ID = 0x43505045

user32 = ctypes.WinDLL("user32", use_last_error=True)
gdi32 = ctypes.WinDLL("gdi32", use_last_error=True)
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
psapi = ctypes.WinDLL("psapi", use_last_error=True)
user32.SetProcessDpiAwarenessContext.argtypes = [ctypes.c_void_p]
user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))

LRESULT = ctypes.c_ssize_t
WNDENUMPROC = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
user32.EnumWindows.argtypes = [WNDENUMPROC, wintypes.LPARAM]
user32.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
user32.GetClassNameW.argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]
user32.IsWindowVisible.argtypes = [wintypes.HWND]
user32.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
user32.SendMessageTimeoutW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, ctypes.c_void_p,
                                       wintypes.UINT, wintypes.UINT, ctypes.POINTER(ctypes.c_size_t)]
user32.SendMessageTimeoutW.restype = LRESULT
user32.GetWindowRect.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.RECT)]
user32.GetWindowDC.argtypes = [wintypes.HWND]
user32.GetWindowDC.restype = wintypes.HDC
user32.ReleaseDC.argtypes = [wintypes.HWND, wintypes.HDC]
user32.PrintWindow.argtypes = [wintypes.HWND, wintypes.HDC, wintypes.UINT]
gdi32.CreateCompatibleDC.argtypes = [wintypes.HDC]
gdi32.CreateCompatibleDC.restype = wintypes.HDC
gdi32.CreateCompatibleBitmap.argtypes = [wintypes.HDC, ctypes.c_int, ctypes.c_int]
gdi32.CreateCompatibleBitmap.restype = wintypes.HBITMAP
gdi32.SelectObject.argtypes = [wintypes.HDC, wintypes.HGDIOBJ]
gdi32.SelectObject.restype = wintypes.HGDIOBJ
gdi32.DeleteObject.argtypes = [wintypes.HGDIOBJ]
gdi32.DeleteDC.argtypes = [wintypes.HDC]
gdi32.GetDIBits.argtypes = [wintypes.HDC, wintypes.HBITMAP, wintypes.UINT, wintypes.UINT, ctypes.c_void_p,
                            ctypes.c_void_p, wintypes.UINT]
kernel32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
kernel32.OpenProcess.restype = wintypes.HANDLE
kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
psapi.GetProcessMemoryInfo.argtypes = [wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD]


class COPYDATASTRUCT(ctypes.Structure):
    _fields_ = [("dwData", ctypes.c_size_t), ("cbData", wintypes.DWORD), ("lpData", ctypes.c_void_p)]


class MEMORY(ctypes.Structure):
    _fields_ = [("cb", wintypes.DWORD), ("faults", wintypes.DWORD)] + [
        (n, ctypes.c_size_t) for n in ("peakWs", "ws", "a", "b", "c", "d", "pagefile", "peakPagefile", "private")]


class PROCESSENTRY(ctypes.Structure):
    _fields_ = [("dwSize", wintypes.DWORD), ("usage", wintypes.DWORD), ("pid", wintypes.DWORD),
                ("heap", ctypes.c_size_t), ("module", wintypes.DWORD), ("threads", wintypes.DWORD),
                ("parent", wintypes.DWORD), ("pri", wintypes.LONG), ("flags", wintypes.DWORD),
                ("exe", wintypes.WCHAR * 260)]


kernel32.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
kernel32.CreateToolhelp32Snapshot.argtypes = [wintypes.DWORD, wintypes.DWORD]
kernel32.Process32FirstW.argtypes = kernel32.Process32NextW.argtypes = [wintypes.HANDLE, ctypes.POINTER(PROCESSENTRY)]


def send(hwnd, msg, wparam=0, lparam=None, timeout_ms=5000):
    """SendMessage。timeout_ms 以内に返らなければ RuntimeError (= UI が止まっている)。"""
    result = ctypes.c_size_t()
    if not user32.SendMessageTimeoutW(hwnd, msg, wparam, lparam, 0x0002, timeout_ms, ctypes.byref(result)):
        raise RuntimeError(f"{timeout_ms}ms 以内に返事がない (UI が止まっているか、終了した)")
    return result.value


def capture(hwnd):
    """(幅, 高さ, BGRA の bytes)。PrintWindow なので、隠れていても撮れる。"""
    r = wintypes.RECT()
    user32.GetWindowRect(hwnd, ctypes.byref(r))
    w, h = r.right - r.left, r.bottom - r.top
    if w <= 0 or h <= 0:
        raise RuntimeError("ウィンドウの大きさが 0")
    dc = user32.GetWindowDC(hwnd)
    mem = gdi32.CreateCompatibleDC(dc)
    bmp = gdi32.CreateCompatibleBitmap(dc, w, h)
    old = gdi32.SelectObject(mem, bmp)
    user32.PrintWindow(hwnd, mem, 2)  # PW_RENDERFULLCONTENT
    gdi32.SelectObject(mem, old)
    header = ctypes.create_string_buffer(struct.pack("<IiiHHIIiiII", 40, w, -h, 1, 32, 0, 0, 0, 0, 0, 0), 44)
    buf = ctypes.create_string_buffer(w * h * 4)
    gdi32.GetDIBits(mem, bmp, 0, h, buf, header, 0)
    gdi32.DeleteObject(bmp)
    gdi32.DeleteDC(mem)
    user32.ReleaseDC(hwnd, dc)
    return w, h, buf.raw


def save_png(path, w, h, bgra):
    rgb = bytearray(w * h * 3)
    rgb[0::3], rgb[1::3], rgb[2::3] = bgra[2::4], bgra[1::4], bgra[0::4]
    rows = b"".join(b"\0" + bytes(rgb[y * w * 3:(y + 1) * w * 3]) for y in range(h))

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    Path(path).write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) +
                           chunk(b"IDAT", zlib.compress(rows, 6)) + chunk(b"IEND", b""))



# ---- テストのウィンドウを内蔵ディスプレイに出す ----
# ウィンドウは起動時のマウスカーソルのあるディスプレイに出るので、ユーザーが外部ディスプレイで作業していると
# そちらに出て邪魔になる。state.json の "window" に内蔵ディスプレイの位置を書いておき、そこに出す

class _LUID(ctypes.Structure):
    _fields_ = [("LowPart", wintypes.DWORD), ("HighPart", wintypes.LONG)]


class _PathSource(ctypes.Structure):
    _fields_ = [("adapterId", _LUID), ("id", wintypes.UINT), ("modeInfoIdx", wintypes.UINT), ("statusFlags", wintypes.UINT)]


class _PathTarget(ctypes.Structure):
    _fields_ = [("adapterId", _LUID), ("id", wintypes.UINT), ("modeInfoIdx", wintypes.UINT), ("outputTechnology", wintypes.UINT),
                ("rotation", wintypes.UINT), ("scaling", wintypes.UINT), ("refreshN", wintypes.UINT), ("refreshD", wintypes.UINT),
                ("scanLineOrdering", wintypes.UINT), ("targetAvailable", wintypes.BOOL), ("statusFlags", wintypes.UINT)]


class _PathInfo(ctypes.Structure):
    _fields_ = [("sourceInfo", _PathSource), ("targetInfo", _PathTarget), ("flags", wintypes.UINT)]


class _ModeInfo(ctypes.Structure):
    _fields_ = [("infoType", wintypes.UINT), ("id", wintypes.UINT), ("adapterId", _LUID), ("data", ctypes.c_byte * 48)]


class _SourceName(ctypes.Structure):
    _fields_ = [("type", wintypes.UINT), ("size", wintypes.UINT), ("adapterId", _LUID), ("id", wintypes.UINT),
                ("viewGdiDeviceName", wintypes.WCHAR * 32)]


class _MonitorInfoEx(ctypes.Structure):
    _fields_ = [("cbSize", wintypes.DWORD), ("rcMonitor", wintypes.RECT), ("rcWork", wintypes.RECT), ("dwFlags", wintypes.DWORD),
                ("szDevice", wintypes.WCHAR * 32)]


_MONITORENUMPROC = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HMONITOR, wintypes.HDC, ctypes.POINTER(wintypes.RECT), wintypes.LPARAM)
_OUTPUT_INTERNAL = 0x80000000


def _internal_display_name():
    try:
        n_paths, n_modes = wintypes.UINT(), wintypes.UINT()
        if user32.GetDisplayConfigBufferSizes(2, ctypes.byref(n_paths), ctypes.byref(n_modes)) != 0:  # QDC_ONLY_ACTIVE_PATHS
            return None
        paths, modes = (_PathInfo * n_paths.value)(), (_ModeInfo * n_modes.value)()
        if user32.QueryDisplayConfig(2, ctypes.byref(n_paths), paths, ctypes.byref(n_modes), modes, None) != 0:
            return None
        for path in paths[:n_paths.value]:
            if path.targetInfo.outputTechnology != _OUTPUT_INTERNAL:
                continue
            name = _SourceName(type=1, size=ctypes.sizeof(_SourceName), adapterId=path.sourceInfo.adapterId, id=path.sourceInfo.id)
            if user32.DisplayConfigGetDeviceInfo(ctypes.byref(name)) == 0:
                return name.viewGdiDeviceName
    except Exception:
        pass
    return None


def internal_window_placement():
    """内蔵ディスプレイ (無ければメイン) の作業領域の中央 85% を、state.json の "window" の形で返す。"""
    want = _internal_display_name()
    found = []

    def each(h, *_):
        mi = _MonitorInfoEx()
        mi.cbSize = ctypes.sizeof(mi)
        if user32.GetMonitorInfoW(h, ctypes.byref(mi)):
            found.append(mi)
        return True

    user32.EnumDisplayMonitors(None, None, _MONITORENUMPROC(each), 0)
    pick = next((m for m in found if want and m.szDevice == want), None) or next((m for m in found if m.dwFlags & 1), None)
    if not pick:
        return None
    work, mon = pick.rcWork, pick.rcMonitor
    w, h = (work.right - work.left) * 85 // 100, (work.bottom - work.top) * 85 // 100
    # placement() と同じく、作業領域が画面の端からずれている分を足したスクリーン座標
    x = work.left + (work.right - work.left - w) // 2
    y = work.top + (work.bottom - work.top - h) // 2
    return {"x": x, "y": y, "w": w, "h": h, "max": False}


def _place_on_internal_display(data_dir):
    state_file = Path(data_dir) / "state.json"
    try:
        state = json.loads(state_file.read_text("utf-8")) if state_file.exists() else {}
    except Exception:
        return
    if not isinstance(state, dict) or "window" in state:
        return
    placement = internal_window_placement()
    if placement:
        state["window"] = placement
        state_file.write_text(json.dumps(state, ensure_ascii=False), "utf-8")


def _pre_trust(data, paths):
    """信頼の確認が出ないように、テストで開くドライブを state.json の "trusted" に足しておく。
    .git を持つフォルダーは、上のフォルダーを信頼していても聞くので、そのフォルダーも足す。"""
    f = Path(data) / "state.json"
    try:
        state = json.loads(f.read_text("utf-8"))
    except (OSError, ValueError):
        state = {}
    trusted = state.get("trusted", [])
    for p in paths:
        full = Path(p).resolve()
        repos = [str(d) for d in [full, *full.parents] if (d / ".git").exists()]
        for entry in [full.anchor, str(full), *repos]:
            if entry not in trusted:
                trusted.append(entry)
    state["trusted"] = trusted
    f.write_text(json.dumps(state, ensure_ascii=False), "utf-8")


class App:
    def __init__(self, exe, data_dir, arg=None, shots=None, extra_env=None, timeout=15, trust=True):
        self.data = Path(data_dir)
        self.data.mkdir(parents=True, exist_ok=True)
        self.shots = Path(shots or self.data)
        self.shots.mkdir(parents=True, exist_ok=True)
        env = dict(os.environ, CPP_EDITOR_TEST="1", CPP_EDITOR_DATA=str(self.data), CPP_EDITOR_LANG="ja")
        # AI 連携の lock ファイルを、本物の ~/.claude/ide に作らない (使う Claude Code から見えてしまう)
        env["CLAUDE_CONFIG_DIR"] = str(self.data / "claude-config")
        for k, v in (extra_env or {}).items():
            if v is None:
                env.pop(k, None)
            else:
                env[k] = v
        if env.get("CPP_EDITOR_DATA") == str(self.data):
            _place_on_internal_display(self.data)
            if trust:
                _pre_trust(self.data, [self.data, ROOT] + ([arg] if arg else []))
        self.proc = subprocess.Popen([str(exe)] + ([str(arg)] if arg else []), env=env, cwd=str(self.data))
        try:
            self.hwnd = self._find(timeout)
        except Exception:
            self.kill()
            raise

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.kill()

    def _find(self, timeout):
        end = time.time() + timeout
        while time.time() < end:
            if self.proc.poll() is not None:
                raise RuntimeError(f"起動してすぐ終了した (終了コード {self.proc.returncode})")
            for hwnd, cls in self.windows():
                if cls == WINDOW_CLASS:
                    return hwnd
            time.sleep(0.01)
        raise RuntimeError("メインのウィンドウが出ない")

    def windows(self):
        """このプロセスの、見えているトップレベルのウィンドウ (hwnd, クラス名)。"""
        found = []

        def each(hwnd, _):
            pid = wintypes.DWORD()
            user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
            if pid.value == self.proc.pid and user32.IsWindowVisible(hwnd):
                name = ctypes.create_unicode_buffer(256)
                user32.GetClassNameW(hwnd, name, 256)
                found.append((hwnd, name.value))
            return True

        user32.EnumWindows(WNDENUMPROC(each), 0)
        return found

    # ---- 中との会話 ----
    def ask(self, op, timeout_ms=5000, **args):
        payload = json.dumps(dict(op=op, **args), ensure_ascii=False).encode("utf-8")
        reply = self.data / "test-reply.json"
        reply.unlink(missing_ok=True)
        buf = ctypes.create_string_buffer(payload, len(payload))
        cds = COPYDATASTRUCT(COPYDATA_ID, len(payload), ctypes.cast(buf, ctypes.c_void_p))
        if send(self.hwnd, 0x004A, 0, ctypes.byref(cds), timeout_ms) != 1:
            raise RuntimeError(f"op {op} が受け付けられない")
        answer = json.loads(reply.read_text("utf-8"))
        if isinstance(answer, dict) and answer.get("error"):
            raise RuntimeError(f"op {op}: {answer['error']}")
        return answer

    def state(self):
        return self.ask("state")

    def command(self, command_id):
        """コマンドの実行を予約する (確認のウィンドウが出ても待たされない)。無いか無効ならエラー。"""
        self.ask("command", id=command_id)
        self._settle()

    def key(self, chord):
        """ "Ctrl+F9" など。アプリの中で修飾キーの状態を作り、本物と同じ経路 (割り当て → ウィンドウ) を通す。"""
        self.ask("key", chord=chord)
        self._settle()

    def _settle(self):
        """予約した操作が始まるまで待つ。WM_COPYDATA は予約分より先に届くので、pending (始まっていない数) を見る。"""
        end = time.time() + 10
        while self.state()["pending"]:
            if time.time() > end:
                raise RuntimeError("予約した操作が始まらない")
            time.sleep(0.005)

    def type(self, text):
        """フォーカスのあるウィンドウへ WM_CHAR。"""
        self.ask("type", text=text)

    def open(self, path, line=-1, col=0):
        self.ask("open", path=str(path), line=line, col=col)

    def text(self):
        return self.ask("text")["text"]

    def wait(self, what, cond, timeout=20):
        """cond(state) が真になるまで待ち、その値を返す。時間切れなら最後の状態を出して失敗。"""
        end = time.time() + timeout
        s = None
        while time.time() < end:
            if self.proc.poll() is not None:
                raise RuntimeError(f"{what}: 途中で終了した (終了コード {self.proc.returncode})")
            s = self.state()
            got = cond(s)
            if got:
                return got
            time.sleep(0.05)
        raise RuntimeError(f"{what}: {timeout} 秒待っても変わらない。最後の状態:\n" +
                           json.dumps(s, ensure_ascii=False, indent=1)[:4000])

    def post(self, msg, wparam=0, lparam=0, hwnd=None):
        user32.PostMessageW(hwnd or self.hwnd, msg, wparam, lparam)

    def click(self, hwnd, x, y):
        """クライアント座標 (物理ピクセル) を左クリック。"""
        lp = (int(y) << 16) | (int(x) & 0xFFFF)
        self.post(0x0200, 0, lp, hwnd)
        self.post(0x0201, 1, lp, hwnd)
        self.post(0x0202, 0, lp, hwnd)

    def max_stall_ms(self, seconds):
        """seconds の間 WM_NULL を送り続け、一番遅かった返事 (ms)。UI が止まらないことの確認。"""
        worst, end = 0.0, time.perf_counter() + seconds
        while time.perf_counter() < end:
            t = time.perf_counter()
            send(self.hwnd, 0, timeout_ms=10000)
            worst = max(worst, (time.perf_counter() - t) * 1000)
            time.sleep(0.003)
        return worst

    def children(self, name):
        """直接の子プロセスのうち、exe の名前が name のものの PID。"""
        snap = kernel32.CreateToolhelp32Snapshot(0x2, 0)
        e = PROCESSENTRY(dwSize=ctypes.sizeof(PROCESSENTRY))
        found, more = [], kernel32.Process32FirstW(snap, ctypes.byref(e))
        while more:
            if e.parent == self.proc.pid and e.exe.lower() == name.lower():
                found.append(e.pid)
            more = kernel32.Process32NextW(snap, ctypes.byref(e))
        kernel32.CloseHandle(snap)
        return found

    # ---- 見た目と計測 ----
    def shot(self, name, hwnd=None):
        path = self.shots / f"{name}.png"
        save_png(path, *capture(hwnd or self.hwnd))
        return path

    def memory_mb(self):
        h = kernel32.OpenProcess(0x1000 | 0x0010, False, self.proc.pid)
        m = MEMORY(cb=ctypes.sizeof(MEMORY))
        psapi.GetProcessMemoryInfo(h, ctypes.byref(m), ctypes.sizeof(m))
        kernel32.CloseHandle(h)
        return m.private / 1048576

    def close(self, timeout=5):
        """× ボタンと同じ。終了コードを返す。終わらなければ例外。"""
        self.post(0x0010)
        return self.proc.wait(timeout)

    def kill(self):
        if self.proc.poll() is None:
            self.proc.kill()
            self.proc.wait(10)


# ---- 確認スクリプトの枠 ----
class Checker:
    def __init__(self):
        self.failed = []

    def ok(self, name, cond, detail=""):
        print(("OK   " if cond else "NG   ") + name + (f"  ({detail})" if detail != "" else ""), flush=True)
        if not cond:
            self.failed.append(name)

    def step(self, name, func):
        """func の例外も NG にして、次へ進む。"""
        try:
            func()
        except Exception as e:  # noqa: BLE001
            self.ok(name, False, e)

    def finish(self):
        print(f"\n{'すべて OK' if not self.failed else 'NG: ' + ', '.join(self.failed)}")
        sys.exit(1 if self.failed else 0)


def setup(task):
    """--dir build-u1 を受け取り、exe と、毎回空にする作業フォルダを返す。"""
    sys.stdout.reconfigure(encoding="utf-8")
    p = argparse.ArgumentParser()
    p.add_argument("--dir", required=True, help="ビルドフォルダ (リポジトリの根から)")
    p.add_argument("--exe", help="インストールしたものなど、別の場所の exe を試すとき")
    args = p.parse_args()
    build = (ROOT / args.dir).resolve()
    if ROOT not in build.parents or not build.name.startswith("build"):
        sys.exit("--dir はリポジトリの中の build* にすること")
    exe = Path(args.exe) if args.exe else build / "PrestoIDE.exe"
    if not exe.exists():
        sys.exit(f"{exe} がない")
    work = build / "gui" / task
    if work.exists():
        def writable(fn, path, _):  # .git/objects は読み取り専用
            os.chmod(path, 0o666)
            fn(path)

        shutil.rmtree(work, onexc=writable)
    work.mkdir(parents=True)
    print(f"画像と作業フォルダ: {work}")
    return exe, work


MAIN_CPP = """\
#include <iostream>
#include <string>
#include <vector>

#include "shape.h"

int total(const std::vector<int>& values) {
    int sum = 0;
    for (int v : values) {
        sum += v * 3;
    }
    return sum;
}

int main() {
    std::vector<int> values{1, 2, 3};
    std::string name = "日本語";
    int result = total(values);
    std::cout << name << " " << result << " " << area(Shape{2, 5}) << std::endl;
    return 0;
}
"""


def make_project(folder, broken=False):
    """小さな CMake プロジェクト (exe: hello、lib: shape)。

    空の .git を置く。無いと、上にあるこのリポジトリの根がプロジェクトとして選ばれてしまう。
    """
    folder = Path(folder)
    (folder / "src").mkdir(parents=True, exist_ok=True)
    (folder / ".git").mkdir(exist_ok=True)
    (folder / "CMakeLists.txt").write_text(
        "cmake_minimum_required(VERSION 3.20)\nproject(hello CXX)\nset(CMAKE_CXX_STANDARD 20)\n"
        "add_library(shape STATIC src/shape.cpp)\nadd_executable(hello src/main.cpp)\n"
        "target_compile_options(hello PRIVATE /utf-8)\ntarget_compile_options(shape PRIVATE /utf-8)\n"
        "target_link_libraries(hello PRIVATE shape)\n" + ("find_package(NoSuchPackage REQUIRED)\n" if broken else ""),
        "utf-8")
    (folder / "src/main.cpp").write_text(MAIN_CPP, "utf-8", newline="\n")
    (folder / "src/shape.h").write_text(
        "#pragma once\nstruct Shape {\n    int width = 0;\n    int height = 0;\n};\nint area(const Shape& s);\n", "utf-8")
    (folder / "src/shape.cpp").write_text(
        '#include "shape.h"\n\nint area(const Shape& s) {\n    return s.width * s.height;\n}\n', "utf-8")
    return folder


def line_of(text, needle):
    """needle を含む最初の行 (0 始まり)。"""
    return next(i for i, l in enumerate(text.splitlines()) if needle in l)
