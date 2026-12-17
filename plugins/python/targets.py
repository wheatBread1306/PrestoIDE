# PrestoIDE の同梱プラグイン python: 実行の対象を返す。
# 標準入力から JSON-RPC の要求 (presto/listTargets) を 1 つ読み、答えを書いて終わる。依存なし。
# 返すもの: pyproject.toml の [project.scripts]、pytest、Ruff (lint と整形)。
import json
import os
import re
import shutil
import sys

LAUNCHER = "{plugin}/bin/python-launch.exe"
RUFF = "{plugin}/bin/ruff.exe"

# Python の例外の場所の行 (File "x.py", line N)。site-packages と標準ライブラリの中は除く。
# pytest の失敗の場所の行 (tests/test_a.py:12: AssertionError)。Ruff の concise の行 (a.py:3:7: F401 ...)
PROBLEMS = [
    {"regex": r'^\s*File "(?!<)((?:(?!site-packages|[\\/]Lib[\\/])[^"])+)", line (\d+)', "file": 1, "line": 2},
    {"regex": r"^(.+?\.pyi?):(\d+): (\w*(?:Error|Exception|Warning)\b.*)$", "file": 1, "line": 2, "message": 3},
    {"regex": r"^(.+?\.pyi?):(\d+):(\d+): (.*)$", "file": 1, "line": 2, "col": 3, "message": 4},
]


def read_request():
    data = sys.stdin.buffer.read()
    head = data.find(b"\r\n\r\n")
    if head < 0:
        return None
    m = re.search(rb"content-length:\s*(\d+)", data[:head], re.I)
    if not m:
        return None
    return json.loads(data[head + 4 : head + 4 + int(m.group(1))].decode("utf-8"))


def write(obj):
    body = json.dumps(obj, ensure_ascii=False).encode("utf-8")
    sys.stdout.buffer.write(b"Content-Length: %d\r\n\r\n" % len(body))
    sys.stdout.buffer.write(body)
    sys.stdout.buffer.flush()


def project_scripts(folder):
    path = os.path.join(folder, "pyproject.toml")
    if not os.path.exists(path):
        return {}
    try:
        import tomllib

        with open(path, "rb") as f:
            data = tomllib.load(f)
        return dict(data.get("project", {}).get("scripts", {}))
    except ImportError:
        pass  # 3.10 以前: [project.scripts] の `名前 = "モジュール:関数"` だけ読む
    scripts, inside = {}, False
    with open(path, encoding="utf-8") as f:
        for line in f:
            s = line.strip()
            if s.startswith("["):
                inside = s == "[project.scripts]"
            elif inside:
                m = re.match(r'^([\w.-]+|"[^"]+")\s*=\s*"([^"]+)"', s)
                if m:
                    scripts[m.group(1).strip('"')] = m.group(2)
    return scripts


def has_pytest(folder):
    if any(os.path.exists(os.path.join(folder, n)) for n in ("pytest.ini", "conftest.py")):
        return True
    if os.path.isdir(os.path.join(folder, "tests")):
        return True
    for name, marker in (("pyproject.toml", "[tool.pytest"), ("tox.ini", "[pytest]"), ("setup.cfg", "[tool:pytest]")):
        try:
            with open(os.path.join(folder, name), encoding="utf-8") as f:
                if marker in f.read():
                    return True
        except OSError:
            pass
    return False


def entry_code(spec):
    """`pkg.mod:func` を呼ぶ 1 行（実行用のターミナルに渡すので、改行は入れない）。フォルダーと src をパスに足すので、インストールしていなくても動く。"""
    mod, _, attr = spec.partition(":")
    attr = attr.strip().split("[")[0].strip()  # extras の `[x]` は捨てる
    call = f"functools.reduce(getattr,{attr!r}.split('.'),m)()" if attr else "m()"
    return (
        "import sys,os,importlib,functools;"
        "sys.path[:0]=[os.getcwd(),os.path.join(os.getcwd(),'src')];"
        f"m=importlib.import_module({mod.strip()!r});sys.exit({call})"
    )


def targets(folder):
    out = []
    use_uv = os.path.exists(os.path.join(folder, "uv.lock")) and shutil.which("uv") is not None
    base = [LAUNCHER, "--folder", folder]

    def debug_for(**kw):
        return {"type": "python", "request": "launch", "cwd": folder, "console": "internalConsole", "justMyCode": True, **kw}

    for name, spec in project_scripts(folder).items():
        venv_exe = os.path.join(folder, ".venv", "Scripts", name + ".exe")
        if use_uv:
            command = base + ["--run", "uv", "run", name]
        elif os.path.exists(venv_exe):
            command = base + ["--run", venv_exe]
        else:
            command = base + ["-c", entry_code(spec)]
        out.append({"name": name, "kind": "run", "command": command, "cwd": folder, "problems": PROBLEMS,
                    "debug": debug_for(name=name, code=entry_code(spec))})

    if has_pytest(folder):
        command = base + (["--run", "uv", "run", "pytest"] if use_uv else ["-m", "pytest"])
        out.append({"name": "pytest", "kind": "build", "command": command, "cwd": folder, "problems": PROBLEMS,
                    "debug": debug_for(name="pytest", module="pytest")})

    out.append({"name": "ruff check", "kind": "build", "command": [RUFF, "check", "--output-format", "concise"], "cwd": folder,
                "problems": PROBLEMS})
    out.append({"name": "ruff format", "kind": "run", "command": [RUFF, "format"], "cwd": folder})
    return out


def main():
    req = read_request()
    if not req or req.get("method") != "presto/listTargets":
        return
    folder = (req.get("params") or {}).get("folder") or os.getcwd()
    try:
        write({"jsonrpc": "2.0", "id": req["id"], "result": targets(folder)})
    except Exception as e:  # noqa: BLE001
        write({"jsonrpc": "2.0", "id": req["id"], "error": {"code": -32603, "message": str(e)}})


main()
