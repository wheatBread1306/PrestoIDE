"""U22: Discord Rich Presence (名前付きパイプ IPC、モード切り替え、再接続、state.json 保存)。
python tests/gui/check_u22.py --dir build-dev
"""
import ctypes
import json
import os
import struct
import threading
import time
from ctypes import wintypes

from guilib import App, Checker, kernel32, make_project, setup

PIPE_ACCESS_DUPLEX = 0x00000003
FILE_FLAG_OVERLAPPED = 0x40000000
PIPE_TYPE_BYTE = 0x00000000
PIPE_READMODE_BYTE = 0x00000000
PIPE_WAIT = 0x00000000
PIPE_UNLIMITED_INSTANCES = 255
INVALID_HANDLE_VALUE = wintypes.HANDLE(-1).value
ERROR_PIPE_CONNECTED = 535
ERROR_IO_PENDING = 997
WAIT_OBJECT_0 = 0


class OVERLAPPED(ctypes.Structure):
    _fields_ = [
        ("Internal", ctypes.c_size_t),
        ("InternalHigh", ctypes.c_size_t),
        ("Offset", wintypes.DWORD),
        ("OffsetHigh", wintypes.DWORD),
        ("hEvent", wintypes.HANDLE),
    ]


kernel32.CreateNamedPipeW.argtypes = [
    wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.DWORD,
    wintypes.DWORD, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p,
]
kernel32.CreateNamedPipeW.restype = wintypes.HANDLE
kernel32.ConnectNamedPipe.argtypes = [wintypes.HANDLE, ctypes.POINTER(OVERLAPPED)]
kernel32.ConnectNamedPipe.restype = wintypes.BOOL
kernel32.DisconnectNamedPipe.argtypes = [wintypes.HANDLE]
kernel32.DisconnectNamedPipe.restype = wintypes.BOOL
kernel32.PeekNamedPipe.argtypes = [
    wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD,
    ctypes.POINTER(wintypes.DWORD), ctypes.POINTER(wintypes.DWORD), ctypes.POINTER(wintypes.DWORD),
]
kernel32.PeekNamedPipe.restype = wintypes.BOOL
kernel32.ReadFile.argtypes = [
    wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD,
    ctypes.POINTER(wintypes.DWORD), ctypes.POINTER(OVERLAPPED),
]
kernel32.ReadFile.restype = wintypes.BOOL
kernel32.WriteFile.argtypes = [
    wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD,
    ctypes.POINTER(wintypes.DWORD), ctypes.POINTER(OVERLAPPED),
]
kernel32.WriteFile.restype = wintypes.BOOL
kernel32.CreateEventW.argtypes = [ctypes.c_void_p, wintypes.BOOL, wintypes.BOOL, wintypes.LPCWSTR]
kernel32.CreateEventW.restype = wintypes.HANDLE
kernel32.SetEvent.argtypes = [wintypes.HANDLE]
kernel32.SetEvent.restype = wintypes.BOOL
kernel32.ResetEvent.argtypes = [wintypes.HANDLE]
kernel32.ResetEvent.restype = wintypes.BOOL
kernel32.WaitForMultipleObjects.argtypes = [wintypes.DWORD, ctypes.POINTER(wintypes.HANDLE), wintypes.BOOL, wintypes.DWORD]
kernel32.WaitForMultipleObjects.restype = wintypes.DWORD
kernel32.GetOverlappedResult.argtypes = [wintypes.HANDLE, ctypes.POINTER(OVERLAPPED), ctypes.POINTER(wintypes.DWORD), wintypes.BOOL]
kernel32.GetOverlappedResult.restype = wintypes.BOOL
kernel32.CancelIoEx.argtypes = [wintypes.HANDLE, ctypes.c_void_p]
kernel32.CancelIoEx.restype = wintypes.BOOL


def encode_frame(op, obj):
    payload = json.dumps(obj, ensure_ascii=False).encode("utf-8")
    return struct.pack("<II", op, len(payload)) + payload


class FakeDiscordServer:
    """テスト用の偽 Discord IPC 名前付きパイプ サーバー。"""

    def __init__(self, pipe_name):
        self.pipe_name = pipe_name
        self.lock = threading.Lock()
        self.handshakes = []
        self.activities = []  # list of (pid, activity_or_none)
        self.connect_count = 0
        self.early = []  # READY より前に届いて捨てた SET_ACTIVITY
        self._stop_event = kernel32.CreateEventW(None, True, False, None)
        self._drop_requested = threading.Event()
        self._allow_accept = threading.Event()
        self._allow_accept.set()
        self._connected = threading.Event()
        self._thread = threading.Thread(target=self._run, daemon=True)
        self._thread.start()

    def _write_overlapped(self, handle, data):
        ev = kernel32.CreateEventW(None, True, False, None)
        try:
            ov = OVERLAPPED(hEvent=ev)
            written = wintypes.DWORD(0)
            ok = kernel32.WriteFile(handle, data, len(data), ctypes.byref(written), ctypes.byref(ov))
            if not ok:
                err = ctypes.get_last_error()
                if err != ERROR_IO_PENDING:
                    return False
                handles = (wintypes.HANDLE * 2)(ev, self._stop_event)
                w = kernel32.WaitForMultipleObjects(2, handles, False, 2000)
                if w != WAIT_OBJECT_0:
                    kernel32.CancelIoEx(handle, None)
                    return False
                if not kernel32.GetOverlappedResult(handle, ctypes.byref(ov), ctypes.byref(written), False):
                    return False
            return written.value == len(data)
        finally:
            kernel32.CloseHandle(ev)

    def _read_chunk(self, handle, size):
        ev = kernel32.CreateEventW(None, True, False, None)
        try:
            ov = OVERLAPPED(hEvent=ev)
            buf = ctypes.create_string_buffer(size)
            got = wintypes.DWORD(0)
            ok = kernel32.ReadFile(handle, buf, size, ctypes.byref(got), ctypes.byref(ov))
            if not ok:
                err = ctypes.get_last_error()
                if err != ERROR_IO_PENDING:
                    return None
                handles = (wintypes.HANDLE * 2)(ev, self._stop_event)
                w = kernel32.WaitForMultipleObjects(2, handles, False, 2000)
                if w != WAIT_OBJECT_0:
                    kernel32.CancelIoEx(handle, None)
                    return None
                if not kernel32.GetOverlappedResult(handle, ctypes.byref(ov), ctypes.byref(got), False):
                    return None
            return buf.raw[:got.value]
        finally:
            kernel32.CloseHandle(ev)

    def _run(self):
        connect_ev = kernel32.CreateEventW(None, True, False, None)
        try:
            while not self._is_stopped():
                if not self._allow_accept.wait(0.05):
                    continue
                if self._is_stopped():
                    break
                h = kernel32.CreateNamedPipeW(
                    self.pipe_name,
                    PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                    PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                    PIPE_UNLIMITED_INSTANCES,
                    65536,
                    65536,
                    0,
                    None,
                )
                if h == INVALID_HANDLE_VALUE:
                    time.sleep(0.05)
                    continue
                try:
                    kernel32.ResetEvent(connect_ev)
                    ov = OVERLAPPED(hEvent=connect_ev)
                    connected = False
                    if kernel32.ConnectNamedPipe(h, ctypes.byref(ov)):
                        connected = True
                    else:
                        err = ctypes.get_last_error()
                        if err == ERROR_PIPE_CONNECTED:
                            connected = True
                        elif err == ERROR_IO_PENDING:
                            handles = (wintypes.HANDLE * 2)(connect_ev, self._stop_event)
                            w = kernel32.WaitForMultipleObjects(2, handles, False, 0xFFFFFFFF)
                            if w == WAIT_OBJECT_0:
                                dummy = wintypes.DWORD(0)
                                connected = bool(kernel32.GetOverlappedResult(h, ctypes.byref(ov), ctypes.byref(dummy), False))
                            else:
                                kernel32.CancelIoEx(h, None)
                    if not connected or self._is_stopped():
                        continue
                    with self.lock:
                        self.connect_count += 1
                    self._drop_requested.clear()
                    self._connected.set()
                    self._serve_client(h)
                finally:
                    self._connected.clear()
                    kernel32.DisconnectNamedPipe(h)
                    kernel32.CloseHandle(h)
        finally:
            kernel32.CloseHandle(connect_ev)

    def _serve_client(self, h):
        buf = bytearray()
        # 本物の Discord と同じく、握手の後しばらくしてから READY を返し、それより前の命令は受け付けない
        ready_at = None
        while not self._is_stopped() and not self._drop_requested.is_set():
            avail = wintypes.DWORD(0)
            if not kernel32.PeekNamedPipe(h, None, 0, None, ctypes.byref(avail), None):
                break
            if ready_at is not None and time.time() >= ready_at:
                ready_at = 0
                self._write_overlapped(h, encode_frame(1, {"cmd": "DISPATCH", "evt": "READY", "data": {}}))
            if avail.value == 0:
                time.sleep(0.01)
                continue
            chunk = self._read_chunk(h, min(avail.value, 65536))
            if not chunk:
                break
            buf.extend(chunk)
            while len(buf) >= 8:
                op, length = struct.unpack_from("<II", buf, 0)
                if len(buf) < 8 + length:
                    break
                raw = bytes(buf[8:8 + length])
                del buf[:8 + length]
                try:
                    msg = json.loads(raw.decode("utf-8"))
                except Exception:
                    continue
                if op == 0:
                    with self.lock:
                        self.handshakes.append(msg)
                    ready_at = time.time() + 0.5
                elif op == 1 and msg.get("cmd") == "SET_ACTIVITY" and ready_at != 0:
                    with self.lock:
                        self.early.append(msg)
                    self._write_overlapped(h, encode_frame(1, {"cmd": "SET_ACTIVITY", "evt": "ERROR", "nonce": msg.get("nonce", ""),
                                                               "data": {"code": 4000, "message": "not ready"}}))
                elif op == 1 and msg.get("cmd") == "SET_ACTIVITY":
                    args = msg.get("args", {})
                    with self.lock:
                        self.activities.append((args.get("pid"), args.get("activity")))
                    self._write_overlapped(h, encode_frame(1, {"cmd": "SET_ACTIVITY", "nonce": msg.get("nonce", ""), "data": {}}))

    def _is_stopped(self):
        return kernel32.WaitForSingleObject(self._stop_event, 0) == WAIT_OBJECT_0

    def drop_and_reopen(self, pause_sec=0.15):
        """今のパイプを閉じて、少し待ってから新しいパイプを立て直す。"""
        self._allow_accept.clear()
        self._drop_requested.set()
        end = time.time() + 3
        while self._connected.is_set() and time.time() < end:
            time.sleep(0.01)
        time.sleep(pause_sec)
        self._allow_accept.set()

    def wait_for(self, desc, pred, timeout=10):
        end = time.time() + timeout
        while time.time() < end:
            with self.lock:
                res = pred(self.handshakes, self.activities, self.connect_count)
            if res:
                return res
            time.sleep(0.02)
        with self.lock:
            raise RuntimeError(
                f"{desc}: タイムアウト (connects={self.connect_count}, handshakes={self.handshakes}, activities={self.activities})"
            )

    def stop(self):
        kernel32.SetEvent(self._stop_event)
        self._allow_accept.set()
        self._thread.join(timeout=3)
        kernel32.CloseHandle(self._stop_event)


def find_menu_item(items, command_id):
    for item in items:
        if item.get("id") == command_id:
            return item
        found = find_menu_item(item.get("children", []), command_id)
        if found:
            return found
    return None


exe, work = setup("u22")
c = Checker()
data_dir = work / "data"
data_dir.mkdir(parents=True, exist_ok=True)
proj = make_project(work / "my_discord_proj")

pipe_prefix = rf"\\.\pipe\presto-test-discord-{os.getpid()}-"
server = FakeDiscordServer(pipe_prefix + "0")
managed_apps = []


def step_discord_ipc():
    env = {
        "CPP_EDITOR_DISCORD_PIPE": pipe_prefix,
        "CPP_EDITOR_DISCORD_RETRY_MS": "250",
    }
    app = App(exe, data_dir, proj, shots=work, extra_env=env)
    managed_apps.append(app)
    app.wait("起動完了", lambda s: s["startupMs"] >= 0 and s, 10)

    # 1. メニューに view.discord がある
    menu = app.ask("menu")
    c.ok("分類なしのコマンドがない", menu["unclassified"] == [], menu["unclassified"])
    item = find_menu_item(menu["items"], "view.discord")
    c.ok("≡ → 表示 に view.discord がある", item is not None and item["text"] == "Discord に表示…", item)

    # 2. 握手の client_id と初期値 (app) の activity
    hs = server.wait_for("握手受信", lambda h, a, n: h[-1] if h else None, timeout=10)
    c.ok("握手の client_id が正しい", hs.get("v") == 1 and hs.get("client_id") == "1582344943844859907", hs)

    first_act = server.wait_for("初期 activity 受信", lambda h, a, n: a[-1] if a else None, timeout=10)
    c.ok("READY を待ってから送っている (起動直後の 1 回目が捨てられない)", server.early == [], server.early)
    pid, act = first_act
    c.ok("初期値 (app) ではプロジェクト名もファイル名も入っていない",
         pid == app.proc.pid and isinstance(act, dict)
         and act.get("details") == "コードを編集中" and "state" not in act
         and proj.name not in json.dumps(act, ensure_ascii=False) and "main.cpp" not in json.dumps(act, ensure_ascii=False)
         and isinstance(act.get("timestamps", {}).get("start"), int) and act["timestamps"]["start"] > 0,
         first_act)

    s_app = app.wait("test_server state の discord", lambda s: s.get("discord", {}).get("connected") and s["discord"].get("sent") and s["discord"], 5)
    c.ok("test_server の discord.mode が app で connected=True",
         s_app["mode"] == "app" and s_app["connected"] is True and proj.name not in str(s_app["sent"]) and "main.cpp" not in str(s_app["sent"]), s_app)

    # 3. view.discord で details に切り替え、main.cpp → shape.h で変わることを確認
    app.open(proj / "src" / "main.cpp")
    app.command("view.discord")
    pick = app.wait("Discord 表示設定の一覧", lambda s: s["pick"] and s["pick"]["visible"] and s["pick"], 5)
    c.ok("view.discord の候補 3 つが出て app が選択中",
         pick["visible"] == ["オフ", "アプリ名のみ", "プロジェクトとファイル名"] and pick["selected"] == 1, pick)
    time.sleep(0.2)
    popups = [h for h, _ in app.windows() if h != app.hwnd]
    app.shot("discord_pick", hwnd=popups[0] if popups else None)

    app.key("Down")
    app.key("Enter")
    app.wait("候補を閉じる", lambda s: not s["pick"], 5)

    det1 = server.wait_for(
        "details (main.cpp) 受信",
        lambda h, a, n: a[-1] if a and isinstance(a[-1][1], dict) and a[-1][1].get("state") == "main.cpp を編集中" else None,
        timeout=10,
    )
    c.ok("details でプロジェクト名と「main.cpp を編集中」が届く",
         det1[1].get("details") == proj.name and det1[1].get("state") == "main.cpp を編集中", det1)

    app.open(proj / "src" / "shape.h")
    det2 = server.wait_for(
        "details (shape.h) 受信",
        lambda h, a, n: a[-1] if a and isinstance(a[-1][1], dict) and a[-1][1].get("state") == "shape.h を編集中" else None,
        timeout=10,
    )
    c.ok("別のファイルを開くと state が変わる",
         det2[1].get("details") == proj.name and det2[1].get("state") == "shape.h を編集中", det2)

    # 4. off にすると activity が null で届く
    app.command("view.discord")
    pick2 = app.wait("Discord 表示設定の一覧 (details 選択中)", lambda s: s["pick"] and s["pick"]["visible"] and s["pick"], 5)
    c.ok("details が選択中になっている", pick2["selected"] == 2, pick2)
    app.key("Up")
    app.key("Up")
    app.key("Enter")
    app.wait("候補を閉じる", lambda s: not s["pick"], 5)

    cleared = server.wait_for(
        "off の activity=null 受信",
        lambda h, a, n: a[-1] if a and a[-1][1] is None else None,
        timeout=10,
    )
    c.ok("off にすると activity が null で届く", cleared[1] is None, cleared)

    s_off = app.wait("off 状態の反映", lambda s: s.get("discord", {}).get("mode") == "off" and not s["discord"].get("connected") and s["discord"], 5)
    c.ok("off で connected=False、sent=None になる", s_off["sent"] is None, s_off)

    # 5. details に戻してから偽パイプを閉じて立て直し、自動再接続と再送を確認
    app.command("view.discord")
    app.wait("Discord 表示設定の一覧 (off 選択中)", lambda s: s["pick"] and s["pick"]["visible"] and s["pick"], 5)
    app.key("Down")
    app.key("Down")
    app.key("Enter")
    app.wait("候補を閉じる", lambda s: not s["pick"], 5)

    server.wait_for(
        "details 再接続後の送信",
        lambda h, a, n: a[-1] if a and isinstance(a[-1][1], dict) and a[-1][1].get("state") == "shape.h を編集中" and len(h) >= 2 else None,
        timeout=10,
    )
    with server.lock:
        before_hs = len(server.handshakes)
        before_act = len(server.activities)

    server.drop_and_reopen(pause_sec=0.15)
    re_hs = server.wait_for("パイプ再作成後の再握手", lambda h, a, n: h[-1] if len(h) > before_hs else None, timeout=10)
    re_act = server.wait_for(
        "パイプ再作成後の再送",
        lambda h, a, n: a[-1] if len(a) > before_act and isinstance(a[-1][1], dict) and a[-1][1].get("state") == "shape.h を編集中" else None,
        timeout=10,
    )
    c.ok("偽パイプを閉じて立て直すと自動で再接続して送り直す",
         re_hs.get("client_id") == "1582344943844859907" and re_act[1].get("details") == proj.name,
         (re_hs, re_act))

    # 6. state.json に残り、終了時に activity=null を送る
    saved = json.loads((data_dir / "state.json").read_text("utf-8"))
    c.ok('state.json に "discord": "details" が残る', saved.get("discord") == "details", saved.get("discord"))

    with server.lock:
        before_close_act = len(server.activities)
    c.ok("アプリを閉じる", app.close(10) == 0)
    close_clear = server.wait_for(
        "終了時の activity=null 受信",
        lambda h, a, n: a[-1] if len(a) > before_close_act and a[-1][1] is None else None,
        timeout=5,
    )
    c.ok("終了時に activity が null で消される", close_clear[1] is None, close_clear)

    # 7. 次の起動でも state.json の "discord": "details" が効く
    with server.lock:
        before_restart_act = len(server.activities)
    app2 = App(exe, data_dir, proj, shots=work, extra_env=env)
    managed_apps.append(app2)
    app2.wait("再起動完了", lambda s: s["startupMs"] >= 0 and s, 10)
    restarted_act = server.wait_for(
        "再起動後の details 送信",
        lambda h, a, n: a[-1] if len(a) > before_restart_act and isinstance(a[-1][1], dict) and a[-1][1].get("details") == proj.name else None,
        timeout=10,
    )
    c.ok("次の起動でも state.json の discord=details が効く",
         restarted_act[1].get("details") == proj.name and restarted_act[1].get("state") == "shape.h を編集中",
         restarted_act)
    c.ok("再起動したアプリを閉じる", app2.close(10) == 0)


try:
    c.step("discord_ipc", step_discord_ipc)
finally:
    for a in reversed(managed_apps):
        a.kill()
    server.stop()

c.finish()
