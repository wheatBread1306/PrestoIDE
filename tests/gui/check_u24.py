"""U24: AI 連携 (MCP サーバー、lock ファイル、名前付きパイプ、WebSocket、openDiff、--mcp 橋渡し)。
python tests/gui/check_u24.py --dir build-dev
"""
import base64
import ctypes
from ctypes import wintypes
import json
import os
import socket
import struct
import subprocess
import tempfile
import threading
import time
from pathlib import Path

from guilib import App, Checker, make_project, setup

_k32 = ctypes.WinDLL("kernel32", use_last_error=True)


class _OVERLAPPED(ctypes.Structure):
    _fields_ = [
        ("Internal", ctypes.c_size_t),
        ("InternalHigh", ctypes.c_size_t),
        ("Offset", wintypes.DWORD),
        ("OffsetHigh", wintypes.DWORD),
        ("hEvent", wintypes.HANDLE),
    ]


_k32.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p,
                             wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
_k32.CreateFileW.restype = wintypes.HANDLE
_k32.CreateEventW.argtypes = [ctypes.c_void_p, wintypes.BOOL, wintypes.BOOL, wintypes.LPCWSTR]
_k32.CreateEventW.restype = wintypes.HANDLE
_k32.ReadFile.argtypes = [wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD,
                          ctypes.POINTER(wintypes.DWORD), ctypes.POINTER(_OVERLAPPED)]
_k32.WriteFile.argtypes = [wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD,
                           ctypes.POINTER(wintypes.DWORD), ctypes.POINTER(_OVERLAPPED)]
_k32.GetOverlappedResult.argtypes = [wintypes.HANDLE, ctypes.POINTER(_OVERLAPPED),
                                     ctypes.POINTER(wintypes.DWORD), wintypes.BOOL]
_k32.CancelIoEx.argtypes = [wintypes.HANDLE, ctypes.c_void_p]
_k32.CloseHandle.argtypes = [wintypes.HANDLE]

_INVALID_HANDLE = wintypes.HANDLE(-1).value
_ERROR_IO_PENDING = 997
_GENERIC_READ = 0x80000000
_GENERIC_WRITE = 0x40000000
_OPEN_EXISTING = 3
_FILE_FLAG_OVERLAPPED = 0x40000000

exe, work = setup("u24")
c = Checker()
proj = make_project(work / "proj")
claude_dir = work / "claude-config"
# プロジェクトの外は、リポジトリの外 (%TEMP%) に作る。ブリッジは親をさかのぼってウィンドウを探すので、
# work の下だと、このリポジトリを開いている PrestoIDE につながってしまう
outside_dir = Path(tempfile.mkdtemp(prefix="presto-u24-outside-"))

EXPECTED_TOOLS = {
    "getWorkspaceFolders",
    "getOpenEditors",
    "getCurrentSelection",
    "getLatestSelection",
    "openFile",
    "getDiagnostics",
    "checkDocumentDirty",
    "saveDocument",
    "openDiff",
    "close_tab",
    "closeAllDiffTabs",
}

target_file = proj / "src/main.cpp"
original_content = target_file.read_text("utf-8")


class PipeClient:
    """名前付きパイプ上の JSON-RPC (1 行 1 JSON) クライアント (OVERLAPPED で送受信を並行実行)。"""

    def __init__(self, pipe_name):
        h = _k32.CreateFileW(pipe_name, _GENERIC_READ | _GENERIC_WRITE, 0, None,
                             _OPEN_EXISTING, _FILE_FLAG_OVERLAPPED, None)
        if h == _INVALID_HANDLE:
            raise OSError(f"CreateFileW({pipe_name}) failed: {ctypes.get_last_error()}")
        self._h = h
        self._buf = bytearray()
        self._next_id = 1
        self.notifications = []
        self._lock = threading.Lock()
        self._write_lock = threading.Lock()
        self._responses = {}
        self._cond = threading.Condition(self._lock)
        self._closed = False
        self._reader = threading.Thread(target=self._read_loop, daemon=True)
        self._reader.start()

    def _read_chunk(self):
        ev = _k32.CreateEventW(None, True, False, None)
        try:
            ov = _OVERLAPPED()
            ov.hEvent = ev
            buf = ctypes.create_string_buffer(4096)
            got = wintypes.DWORD(0)
            ok = _k32.ReadFile(self._h, buf, 4096, ctypes.byref(got), ctypes.byref(ov))
            if not ok:
                err = ctypes.get_last_error()
                if err != _ERROR_IO_PENDING:
                    return b""
                if not _k32.GetOverlappedResult(self._h, ctypes.byref(ov), ctypes.byref(got), True):
                    return b""
            return buf.raw[: got.value]
        finally:
            _k32.CloseHandle(ev)

    def _write_all(self, data: bytes):
        with self._write_lock:
            ev = _k32.CreateEventW(None, True, False, None)
            try:
                ov = _OVERLAPPED()
                ov.hEvent = ev
                sent = wintypes.DWORD(0)
                ok = _k32.WriteFile(self._h, data, len(data), ctypes.byref(sent), ctypes.byref(ov))
                if not ok:
                    err = ctypes.get_last_error()
                    if err != _ERROR_IO_PENDING:
                        raise OSError(f"WriteFile failed: {err}")
                    if not _k32.GetOverlappedResult(self._h, ctypes.byref(ov), ctypes.byref(sent), True):
                        raise OSError(f"GetOverlappedResult(write) failed: {ctypes.get_last_error()}")
            finally:
                _k32.CloseHandle(ev)

    def _read_loop(self):
        try:
            while True:
                chunk = self._read_chunk()
                if not chunk:
                    break
                self._buf.extend(chunk)
                while True:
                    nl = self._buf.find(b"\n")
                    if nl < 0:
                        break
                    line = bytes(self._buf[:nl]).decode("utf-8", errors="replace").strip()
                    del self._buf[: nl + 1]
                    if not line:
                        continue
                    msg = json.loads(line)
                    with self._cond:
                        if "id" in msg and msg["id"] is not None:
                            self._responses[msg["id"]] = msg
                        else:
                            self.notifications.append(msg)
                        self._cond.notify_all()
        except Exception:
            pass
        finally:
            with self._cond:
                self._closed = True
                self._cond.notify_all()

    def request(self, method, params=None, timeout=10.0):
        with self._lock:
            rid = self._next_id
            self._next_id += 1
        payload = {"jsonrpc": "2.0", "id": rid, "method": method}
        if params is not None:
            payload["params"] = params
        raw = (json.dumps(payload, ensure_ascii=False) + "\n").encode("utf-8")
        self._write_all(raw)
        end = time.time() + timeout
        with self._cond:
            while rid not in self._responses:
                if self._closed:
                    raise RuntimeError(f"pipe closed while waiting for {method}")
                rem = end - time.time()
                if rem <= 0:
                    raise TimeoutError(f"timeout waiting for {method}")
                self._cond.wait(rem)
            return self._responses.pop(rid)

    def wait_notification(self, method, predicate=None, timeout=5.0):
        end = time.time() + timeout
        with self._cond:
            while True:
                for n in self.notifications:
                    if n.get("method") == method and (predicate is None or predicate(n)):
                        return n
                if self._closed:
                    return None
                rem = end - time.time()
                if rem <= 0:
                    return None
                self._cond.wait(rem)

    def close(self):
        if self._h and self._h != _INVALID_HANDLE:
            _k32.CancelIoEx(self._h, None)
            _k32.CloseHandle(self._h)
            self._h = _INVALID_HANDLE


def ws_connect(port, token):
    s = socket.create_connection(("127.0.0.1", port), timeout=5.0)
    key = base64.b64encode(os.urandom(16)).decode("ascii")
    req = (
        f"GET / HTTP/1.1\r\n"
        f"Host: 127.0.0.1:{port}\r\n"
        f"Upgrade: websocket\r\n"
        f"Connection: Upgrade\r\n"
        f"Sec-WebSocket-Key: {key}\r\n"
        f"Sec-WebSocket-Version: 13\r\n"
        f"Sec-WebSocket-Protocol: mcp\r\n"
        f"x-claude-code-ide-authorization: {token}\r\n"
        f"\r\n"
    ).encode("ascii")
    s.sendall(req)
    resp = b""
    while b"\r\n\r\n" not in resp:
        part = s.recv(4096)
        if not part:
            break
        resp += part
    header_part, extra = resp.split(b"\r\n\r\n", 1) if b"\r\n\r\n" in resp else (resp, b"")
    status_line = header_part.split(b"\r\n", 1)[0].decode("ascii", errors="replace")
    return s, status_line, extra


def ws_send_text(s, text):
    payload = text.encode("utf-8")
    mask = os.urandom(4)
    header = bytearray([0x81])  # FIN=1, opcode=text
    n = len(payload)
    if n < 126:
        header.append(0x80 | n)
    elif n < 65536:
        header.append(0x80 | 126)
        header.extend(struct.pack("!H", n))
    else:
        header.append(0x80 | 127)
        header.extend(struct.pack("!Q", n))
    header.extend(mask)
    masked = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
    s.sendall(bytes(header) + masked)


def ws_recv_text(s, extra=b""):
    buf = bytearray(extra)

    def read_exact(n):
        while len(buf) < n:
            part = s.recv(4096)
            if not part:
                raise RuntimeError("WebSocket closed early")
            buf.extend(part)
        out = bytes(buf[:n])
        del buf[:n]
        return out

    b0, b1 = read_exact(2)
    length = b1 & 0x7F
    if length == 126:
        length = struct.unpack("!H", read_exact(2))[0]
    elif length == 127:
        length = struct.unpack("!Q", read_exact(8))[0]
    if b1 & 0x80:
        mask = read_exact(4)
        data = bytes(b ^ mask[i % 4] for i, b in enumerate(read_exact(length)))
    else:
        data = read_exact(length)
    return data.decode("utf-8"), bytes(buf)


def diff_owners(app, first, pipe_name, proposed):
    """差分タブは開いた接続のもの。ほかの接続は閉じたり置き換えたりできず、持ち主が切れた後は片付けられる。"""
    second = PipeClient(pipe_name)
    got = {}

    def call(client, name, args, timeout=20.0):
        return client.request("tools/call", {"name": name, "arguments": args}, timeout=timeout)["result"]

    def open_diff(key, client, tab):
        try:
            got[key] = call(client, "openDiff", {"old_file_path": str(target_file), "new_file_path": str(target_file),
                                                 "new_file_contents": proposed, "tab_name": tab})
        except Exception as e:
            got[key] = str(e)

    def diffs():
        return app.state()["ai"]["diffTabs"]

    def texts(key):
        return [x["text"] for x in got.get(key, {}).get("content", [])]

    a = threading.Thread(target=open_diff, args=("a", first, "same"))
    a.start()
    app.wait("1 つ目の接続の差分", lambda st: len(st["ai"]["diffTabs"]) == 1, 10)
    b = threading.Thread(target=open_diff, args=("b", second, "same"))
    b.start()
    app.wait("同じ名前の差分が 2 つ並ぶ", lambda st: len(st["ai"]["diffTabs"]) == 2, 10)
    c.ok("同じ tab_name でもタブの ID と持ち主が分かれる",
         len({d["tabId"] for d in diffs()}) == 2 and len({d["owner"] for d in diffs()}) == 2, diffs())

    third = PipeClient(pipe_name)
    r = call(third, "close_tab", {"tab_name": "same"})
    c.ok("ほかの接続の close_tab は断られる",
         r.get("isError") is True and r["content"][0]["text"].startswith("TAB_NOT_CLOSED") and len(diffs()) == 2, r)
    r = call(third, "closeAllDiffTabs", {})
    c.ok("ほかの接続の closeAllDiffTabs は何も閉じない",
         r["content"][0]["text"] == "CLOSED_0_DIFF_TABS" and len(diffs()) == 2, r)
    third.close()

    r = call(second, "close_tab", {"tab_name": "same"})
    b.join(10)
    c.ok("close_tab は自分の差分だけを閉じる",
         r["content"][0]["text"] == "TAB_CLOSED" and texts("b") == ["DIFF_REJECTED", "same"] and len(diffs()) == 1
         and a.is_alive(), (r, got, diffs()))

    # 持ち主が切れても差分は残り、つなぎ直した接続が片付けられる
    b = threading.Thread(target=open_diff, args=("c", second, "kept"))
    b.start()
    app.wait("2 つ目の接続の差分", lambda st: len(st["ai"]["diffTabs"]) == 2, 10)
    n = len(app.state()["ai"]["clients"])
    second.close()
    app.wait("切断が伝わる", lambda st: len(st["ai"]["clients"]) == n - 1, 10)
    c.ok("持ち主が切れても差分のタブは残る", len(diffs()) == 2, diffs())
    again = PipeClient(pipe_name)
    r = call(again, "closeAllDiffTabs", {})
    c.ok("つなぎ直した接続の closeAllDiffTabs は、持ち主の切れた差分だけを閉じる",
         r["content"][0]["text"] == "CLOSED_1_DIFF_TABS" and [d["tabName"] for d in diffs()] == ["same"] and a.is_alive(),
         (r, diffs()))
    again.close()

    app.ask("ai.pressDiff", tab="same", id="accept")
    a.join(10)
    c.ok("残った差分は利用者が承諾でき、持ち主に返る", texts("a") == ["FILE_SAVED", proposed] and not diffs(), got)


def run_checks(app):
    s = app.wait("MCP サーバーが起動する", lambda st: st["ai"]["running"] and st["ai"]["port"] > 0 and st, 10)
    ai = s["ai"]
    port = ai["port"]
    pipe_name = ai["pipeName"]
    lock_path = Path(ai["lockFile"])

    # 1. lock ファイルの検証
    c.ok("lock ファイルが CLAUDE_CONFIG_DIR 配下に作られる",
         lock_path.exists() and str(lock_path).lower().startswith(str(claude_dir).lower()),
         str(lock_path))
    lock_data = json.loads(lock_path.read_text("utf-8"))
    token = lock_data.get("authToken", "")
    c.ok("lock ファイルの ideName / transport / authToken / pid",
         lock_data.get("ideName") == "PrestoIDE"
         and lock_data.get("transport") == "ws"
         and bool(token)
         and lock_data.get("pid") == app.proc.pid,
         lock_data)
    ws_folders = [Path(p).resolve() for p in lock_data.get("workspaceFolders", [])]
    c.ok("lock ファイルの workspaceFolders にプロジェクトが含まれる",
         proj.resolve() in ws_folders, ws_folders)

    # 2. 名前付きパイプで MCP ツールを呼ぶ
    pipe = PipeClient(pipe_name)
    try:
        init_res = pipe.request("initialize", {
            "protocolVersion": "2024-11-05",
            "capabilities": {},
            "clientInfo": {"name": "check_u24_pipe", "version": "1.0"},
        })
        c.ok("パイプ: initialize が PrestoIDE を返す",
             init_res.get("result", {}).get("serverInfo", {}).get("name") == "PrestoIDE",
             init_res)

        tools_res = pipe.request("tools/list", {})
        tool_names = {t["name"] for t in tools_res.get("result", {}).get("tools", [])}
        c.ok("パイプ: 全ツールが tools/list にある",
             EXPECTED_TOOLS.issubset(tool_names),
             sorted(EXPECTED_TOOLS - tool_names))

        wf_res = pipe.request("tools/call", {"name": "getWorkspaceFolders", "arguments": {}})
        wf_json = json.loads(wf_res["result"]["content"][0]["text"])
        c.ok("パイプ: getWorkspaceFolders がプロジェクトを返す",
             wf_json.get("success") is True and Path(wf_json["rootPath"]).resolve() == proj.resolve(),
             wf_json)

        # openFile で選択し、getCurrentSelection と selection_changed 通知を確かめる
        open_res = pipe.request("tools/call", {
            "name": "openFile",
            "arguments": {
                "filePath": str(target_file),
                "startText": "int main()",
                "makeFrontmost": True,
            },
        })
        c.ok("パイプ: openFile が成功する", not open_res["result"].get("isError"), open_res)

        sel_res = pipe.request("tools/call", {"name": "getCurrentSelection", "arguments": {}})
        sel_json = json.loads(sel_res["result"]["content"][0]["text"])
        c.ok("パイプ: openFile 後の getCurrentSelection が選択範囲を返す",
             sel_json.get("success") is True
             and sel_json.get("text") == "int main()"
             and sel_json.get("selection", {}).get("isEmpty") is False,
             sel_json)

        notif = pipe.wait_notification(
            "selection_changed",
            lambda n: n.get("params", {}).get("text") == "int main()",
            timeout=5.0,
        )
        c.ok("パイプ: selection_changed 通知が届く", notif is not None, pipe.notifications)

        # openFile の line (1 始まり): 指定した行にカーソルが来る。範囲外でも失敗しない
        for want, given in ((3, 3), (1, 1)):
            r = pipe.request("tools/call", {"name": "openFile", "arguments": {"filePath": str(target_file), "line": given, "makeFrontmost": True}})
            sel = json.loads(pipe.request("tools/call", {"name": "getCurrentSelection", "arguments": {}})["result"]["content"][0]["text"])
            c.ok(f"パイプ: openFile の line={given} でカーソルがその行に来る",
                 not r["result"].get("isError") and sel.get("selection", {}).get("start", {}).get("line") == want - 1, (r, sel))
        r = pipe.request("tools/call", {"name": "openFile", "arguments": {"filePath": str(target_file), "line": 99999}})
        c.ok("パイプ: openFile の line が範囲外でも失敗しない", not r["result"].get("isError"), r)

        # ネットワークのパスは、ファイルに触る前に断る (127.0.0.1 の無い共有なので、どこにもつながらない)
        unc = "\\\\127.0.0.1\\none\\x.txt"
        for tool, args in (("openFile", {"filePath": unc}),
                           ("checkDocumentDirty", {"filePath": unc}),
                           ("saveDocument", {"filePath": unc}),
                           ("openDiff", {"old_file_path": unc, "new_file_path": unc,
                                         "new_file_contents": "x", "tab_name": "unc"})):
            r = pipe.request("tools/call", {"name": tool, "arguments": args})
            c.ok(f"パイプ: {tool} は UNC のパスを断る",
                 r["result"].get("isError") is True and "not allowed" in r["result"]["content"][0]["text"], r)

        # フォルダーの外のファイルは、利用者が許したときだけ開く
        outside = work / "outside.txt"
        outside.write_text("secret\n", "utf-8")

        def open_outside(button):
            got = []
            t = threading.Thread(target=lambda: got.append(pipe.request(
                "tools/call", {"name": "openFile", "arguments": {"filePath": str(outside), "startText": "secret"}})))
            t.start()
            d = app.wait("フォルダーの外を開く確認", lambda st: st["dialog"], 10)
            c.ok("確認にファイルのパスが出る", "outside.txt" in d["detail"], d)
            app.ask("dialog", button=button)
            t.join(10)
            app.wait("確認が閉じる", lambda st: st["dialog"] is None, 5)
            return got[0]["result"] if got else {}

        def outside_open():
            r = pipe.request("tools/call", {"name": "getOpenEditors", "arguments": {}})
            return "outside.txt" in r["result"]["content"][0]["text"]

        for button, how in ((-1, "閉じる"), (0, "開かない")):
            r = open_outside(button)
            c.ok(f"確認を「{how}」にすると開かない", r.get("isError") is True and not outside_open(), r)
        r = open_outside(1)
        c.ok("確認を「開く」にすると開く", r.get("isError") is False and outside_open(), r)
        r = pipe.request("tools/call", {"name": "openFile", "arguments": {"filePath": str(outside)}})
        c.ok("開いているファイルは確認しない", not r["result"].get("isError"), r)

        diag_res = pipe.request("tools/call", {"name": "getDiagnostics", "arguments": {}})
        diag_json = json.loads(diag_res["result"]["content"][0]["text"])
        c.ok("パイプ: getDiagnostics が JSON 配列を返す", isinstance(diag_json, list), diag_json)

        # 3. WebSocket: 正しいトークンで握手して tools/list、誤トークンで 401
        ws_bad, status_bad, _ = ws_connect(port, "wrong-token")
        ws_bad.close()
        c.ok("WebSocket: 誤トークンで 401 が返る", "401" in status_bad, status_bad)

        ws_ok, status_ok, extra = ws_connect(port, token)
        try:
            c.ok("WebSocket: 正しいトークンで 101 Switching Protocols", "101" in status_ok, status_ok)
            ws_send_text(ws_ok, json.dumps({"jsonrpc": "2.0", "id": 10, "method": "tools/list", "params": {}}))
            ws_reply_text, _ = ws_recv_text(ws_ok, extra)
            ws_reply = json.loads(ws_reply_text)
            ws_names = {t["name"] for t in ws_reply.get("result", {}).get("tools", [])}
            c.ok("WebSocket: tools/list が返る", EXPECTED_TOOLS.issubset(ws_names), ws_reply)
        finally:
            ws_ok.close()

        # 4. openDiff -> 承諾 (FILE_SAVED) と拒否 (DIFF_REJECTED)
        proposed = original_content.replace("return 0;", "return 42; // proposed")
        diff_holder = {}

        def call_diff(tab_name, content):
            diff_holder["resp"] = pipe.request("tools/call", {
                "name": "openDiff",
                "arguments": {
                    "old_file_path": str(target_file),
                    "new_file_path": str(target_file),
                    "new_file_contents": content,
                    "tab_name": tab_name,
                },
            }, timeout=15.0)

        t1 = threading.Thread(target=call_diff, args=("main.cpp (accept)", proposed))
        t1.start()
        app.wait("差分のタブが開き計算が終わる",
                 lambda st: any(d["tabName"] == "main.cpp (accept)" and not d["state"].get("computing")
                                for d in st["ai"]["diffTabs"]),
                 10)
        app.shot("diff_tab")
        app.ask("ai.pressDiff", tab="main.cpp (accept)", id="accept")
        t1.join(timeout=10)
        r1 = diff_holder.get("resp", {}).get("result", {}).get("content", [])
        c.ok("openDiff 承諾で FILE_SAVED と右の文字列が返る",
             len(r1) == 2 and r1[0].get("text") == "FILE_SAVED" and r1[1].get("text") == proposed,
             r1)
        c.ok("openDiff 承諾でディスクのファイルは書き換わらない",
             target_file.read_text("utf-8") == original_content)

        diff_holder.clear()
        t2 = threading.Thread(target=call_diff, args=("main.cpp (reject)", proposed))
        t2.start()
        app.wait("2 回目の差分タブが開く",
                 lambda st: any(d["tabName"] == "main.cpp (reject)" for d in st["ai"]["diffTabs"]),
                 10)
        app.ask("ai.pressDiff", tab="main.cpp (reject)", id="reject")
        t2.join(timeout=10)
        r2 = diff_holder.get("resp", {}).get("result", {}).get("content", [])
        c.ok("openDiff 拒否で DIFF_REJECTED と tab_name が返る",
             len(r2) == 2 and r2[0].get("text") == "DIFF_REJECTED" and r2[1].get("text") == "main.cpp (reject)",
             r2)
        c.ok("openDiff 拒否でもファイルは書き換わらない",
             target_file.read_text("utf-8") == original_content)

        diff_owners(app, pipe, pipe_name, proposed)
    finally:
        pipe.close()

    # 5. PrestoIDE.exe --mcp の stdio 橋渡し
    bridge_env = dict(os.environ)
    bridge_env.pop("PRESTOIDE_MCP_PIPE", None)
    p_ok = subprocess.Popen(
        [str(exe), "--mcp"],
        cwd=str(proj),
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        env=bridge_env,
    )
    try:
        p_ok.stdin.write((json.dumps({
            "jsonrpc": "2.0",
            "id": 1,
            "method": "initialize",
            "params": {"protocolVersion": "2024-11-05", "clientInfo": {"name": "bridge_test", "version": "1.0"}},
        }) + "\n").encode("utf-8"))
        p_ok.stdin.flush()
        line1 = p_ok.stdout.readline().decode("utf-8").strip()
        p_ok.stdin.write((json.dumps({
            "jsonrpc": "2.0",
            "id": 2,
            "method": "tools/list",
            "params": {},
        }) + "\n").encode("utf-8"))
        p_ok.stdin.flush()
        line2 = p_ok.stdout.readline().decode("utf-8").strip()
        p_ok.stdin.close()
        p_ok.wait(timeout=5)
        lines = [json.loads(ln) for ln in (line1, line2) if ln]
        c.ok("--mcp (プロジェクト内): initialize と tools/list が往復する",
             len(lines) == 2
             and lines[0].get("result", {}).get("serverInfo", {}).get("name") == "PrestoIDE"
             and EXPECTED_TOOLS.issubset({t["name"] for t in lines[1].get("result", {}).get("tools", [])}),
             lines)
    finally:
        if p_ok.poll() is None:
            p_ok.terminate()
            p_ok.wait(timeout=5)

    p_out = subprocess.Popen(
        [str(exe), "--mcp"],
        cwd=str(outside_dir),
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        env=bridge_env,
    )
    try:
        p_out.stdin.write((json.dumps({
            "jsonrpc": "2.0",
            "id": 1,
            "method": "initialize",
            "params": {"protocolVersion": "2024-11-05"},
        }) + "\n").encode("utf-8"))
        p_out.stdin.flush()
        p_out.stdin.close()
        out_bytes, _ = p_out.communicate(timeout=10)
        lines = [json.loads(ln) for ln in out_bytes.decode("utf-8").splitlines() if ln.strip()]
        c.ok("--mcp (プロジェクト外): エラー応答を返して終了する",
             len(lines) >= 1 and "error" in lines[0] and p_out.returncode is not None,
             (p_out.returncode, lines))
    finally:
        if p_out.poll() is None:
            p_out.terminate()
            p_out.wait(timeout=5)


def run_restricted(app):
    """信頼していないフォルダーでは、AI は保存できない。端末を開くと MCP は動く。"""
    app.wait("信頼の確認", lambda st: st["dialog"], 20)
    app.ask("dialog", button=0)
    app.wait("確認が閉じる", lambda st: st["dialog"] is None, 5)
    app.command("terminal.new")
    s = app.wait("制限モードでも端末から MCP が始まる", lambda st: st["ai"]["running"] and st["ai"]["pipeName"] and st, 15)
    pipe = PipeClient(s["ai"]["pipeName"])
    try:
        def call(name, args):
            return pipe.request("tools/call", {"name": name, "arguments": args})["result"]

        r = call("openFile", {"filePath": str(target_file)})
        c.ok("制限モード: openFile はできる", not r.get("isError"), r)
        app.type("// dirty")
        before = target_file.read_text("utf-8")
        r = call("saveDocument", {"filePath": str(target_file)})
        c.ok("制限モード: saveDocument は断られ、ファイルは変わらない",
             r.get("isError") is True and "restricted mode" in r["content"][0]["text"]
             and target_file.read_text("utf-8") == before, r)
    finally:
        pipe.close()


with App(exe, work / "data", proj, shots=work, extra_env={"CLAUDE_CONFIG_DIR": str(claude_dir)}) as app:
    c.step("ai_mcp", lambda: run_checks(app))
with App(exe, work / "data-restricted", proj, shots=work, trust=False,
         extra_env={"CLAUDE_CONFIG_DIR": str(claude_dir)}) as app:
    c.step("restricted", lambda: run_restricted(app))
c.finish()
