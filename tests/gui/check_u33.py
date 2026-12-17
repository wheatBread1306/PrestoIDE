"""U33: プラグインの言語サーバー (TypeScript 7 の tsc --lsp) で、型エラーの波線と問題、補完、定義へ移動。
tools/tsgo (scripts/fetch-tools.ps1) が要る。インストールしたものを試すときは、同梱の plugins\\web を使う。
python tests/gui/check_u33.py --dir build-dev
"""
import json
import sys
from pathlib import Path

from guilib import ROOT, App, Checker, setup

exe, work = setup("u33")
c = Checker()
proj = work / "site"
(proj / "src").mkdir(parents=True)
(proj / "package.json").write_text('{ "name": "site" }\n', "utf-8")
(proj / "tsconfig.json").write_text('{ "compilerOptions": { "strict": true, "target": "es2022" } }\n', "utf-8")
(proj / "src/shape.ts").write_text("export function area(w: number, h: number): number {\n    return w * h;\n}\n", "utf-8")
UTIL = """import { area } from "./shape";
const 名前 = "日本語"; const n: number = "x";
export const values = [1, 2, 3];
export const total = area(2, 3) + 名前.length;
"""
(proj / "src/util.ts").write_text(UTIL, "utf-8")

data = work / "data"
bundled = (exe.parent / "plugins" / "web" / "plugin.json").exists()
if not bundled:
    tsc = ROOT / "tools/tsgo/lib/tsc.exe"
    if not tsc.exists():
        sys.exit("tools/tsgo がない (pwsh -File scripts/fetch-tools.ps1)")
    plugin = data / "plugins" / "ts"
    plugin.mkdir(parents=True)
    (plugin / "plugin.json").write_text(
        json.dumps({"name": "ts", "title": "TypeScript",
                    "languageServers": [{"languages": ["typescript", "typescriptreact", "javascript", "javascriptreact"],
                                         "command": [str(tsc), "--lsp", "--stdio"]}]}),
        "utf-8",
    )


def problems(s):
    return [p for p in s["code"]["problems"] if p["file"].replace("\\", "/").endswith("src/util.ts") and not p["build"]]


with App(exe, data, proj, shots=work) as app:
    app.wait("フォルダーが開く", lambda st: st.get("root") and st, 10)
    app.open(proj / "src/util.ts", 1, 0)
    s = app.wait("型エラーが問題に出る", lambda st: [p for p in problems(st) if "assignable" in p["message"]] and st, 40)
    p = [p for p in problems(s) if "assignable" in p["message"]][0]
    # 「const n」の n は、日本語 3 文字 (9 バイト) の後。UTF-8 のバイト位置で届いていること
    line2 = UTIL.splitlines()[1]
    col_bytes = len(line2[: line2.index("const n") + 6].encode()) + 1
    c.ok("問題の位置 (2 行目、UTF-8 のバイト列)", p["line"] == 2 and p["col"] == col_bytes, p)
    c.ok("波線", any(q["line"] == 1 for q in app.state()["squiggles"]), app.state()["squiggles"])
    app.shot("ts-diagnostics")

    app.ask("caret", line=2, col=len("export const values = [1, 2, 3];"))
    app.type("\nvalues.")
    got = app.wait("補完が出る", lambda st: st["code"]["completion"] and st["code"]["completion"]["items"], 20)
    c.ok("配列のメンバの候補", any("push" in i for i in got), got[:5])
    app.shot("ts-completion")
    app.key("Esc")

    app.ask("caret", line=4, col=len("export const total = ar"))  # 補完で 1 行足したので 4 行目
    app.command("code.definition")
    s = app.wait("定義へ移動", lambda st: st.get("active", "").replace("\\", "/").endswith("src/shape.ts") and st, 15)
    c.ok("shape.ts の area へ", s["caret"]["line"] == 0, s["caret"])

c.finish()
