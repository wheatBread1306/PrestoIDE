"""U32: プラグインの実行対象 (targets) の検出、ビルドエラー診断、開発サーバー URL 検出と停止。
python tests/gui/check_u32.py --dir build-dev
"""
import json

from guilib import App, Checker, setup

exe, work = setup("u32")
c = Checker()

proj = work / "site"
(proj / "src").mkdir(parents=True)
(proj / "package.json").write_text('{"name":"site"}\n', "utf-8")
(proj / "src" / "a.ts").write_text("const x: number = 'bad';\n\n\n", "utf-8")

data = work / "data"
plugin = data / "plugins" / "fake"
plugin.mkdir(parents=True)
(plugin / "plugin.json").write_text(
    json.dumps(
        {
            "name": "fake",
            "title": "Fake",
            "targets": {
                "when": ["package.json"],
                "command": ["cmd", "/d", "/c", "type", "{plugin}\\resp.txt"],
            },
        }
    ),
    "utf-8",
)

targets_payload = [
    {
        "name": "build",
        "kind": "build",
        "command": ["cmd", "/d", "/c", "echo src\\a.ts:3:5 - error TS2322: bad& exit /b 1"],
        "problems": [
            {
                "regex": r"^(.+?):(\d+):(\d+) - (error|warning) (.*)$",
                "file": 1,
                "line": 2,
                "col": 3,
                "severity": 4,
                "message": 5,
            }
        ],
    },
    {
        "name": "dev",
        "kind": "serve",
        "command": ["cmd", "/d", "/c", "echo Local: http://localhost:4321/& powershell -NoProfile -Command Start-Sleep 30"],
        "url": r"Local:\s+(https?://\S+)",
    },
]
body = json.dumps({"jsonrpc": "2.0", "id": 1, "result": targets_payload}).encode("utf-8")
frame = f"Content-Length: {len(body)}\r\n\r\n".encode("ascii") + body
(plugin / "resp.txt").write_bytes(frame)

with App(exe, data, proj, shots=work) as app:
    s = app.wait(
        "プラグインの対象が検出される",
        lambda st: set(st.get("plugin", {}).get("targets", [])) == {"plugin:fake/build", "plugin:fake/dev"} and st,
        15,
    )
    c.ok("targets に 2 件入っている", set(s["plugin"]["targets"]) == {"plugin:fake/build", "plugin:fake/dev"}, s["plugin"])

    app.ask("choose", combo="target", id="plugin:fake/build")
    app.command("build.run")
    s = app.wait(
        "build 実行で src/a.ts の 3 行目にエラーが出る",
        lambda st: any(
            p.get("line") == 3 and p.get("file", "").replace("\\", "/").endswith("src/a.ts")
            for p in st.get("code", {}).get("problems", [])
        )
        and st,
        15,
    )
    c.ok("問題に src/a.ts の 3 行目のエラーが出た", True)

    app.ask("choose", combo="target", id="plugin:fake/dev")
    app.command("build.run")
    s = app.wait(
        "dev サーバーで URL が検出される",
        lambda st: st.get("build", {}).get("run", {}).get("url") == "http://localhost:4321/" and st,
        15,
    )
    c.ok("run.url が http://localhost:4321/", s["build"]["run"].get("url") == "http://localhost:4321/", s["build"]["run"])
    app.shot("plugin-target-run")

    app.command("build.stop")
    s = app.wait(
        "build.stop で dev サーバーが止まる",
        lambda st: not st.get("build", {}).get("run", {}).get("running") and st,
        15,
    )
    c.ok("dev サーバーが止まった", not s["build"]["run"]["running"], s["build"]["run"])

c.finish()
