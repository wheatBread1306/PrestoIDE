"""U31: JavaScript / TypeScript / HTML (Astro) / CSS の色分けと、プラグインが宣言した言語。
CMake のないフォルダーを開き、各ファイルを開いて言語 ID を確かめ、画像を撮る (色は画像を目で見る)。
python tests/gui/check_u31.py --dir build-dev
"""
import json

from guilib import ROOT, App, Checker, setup

exe, work = setup("u31")
c = Checker()
proj = work / "site"
(proj / "src/pages").mkdir(parents=True)
(proj / "package.json").write_text('{\n  "name": "site",\n  "scripts": { "dev": "astro dev", "build": "astro build" }\n}\n', "utf-8")
(proj / "src/util.ts").write_text(
    """// 合計を返す
export interface Item { name: string; price: number }

export async function total(items: Item[]): Promise<number> {
    let sum = 0;
    for (const it of items) sum += it.price * 1.1;
    const label = `合計 ${sum.toFixed(0)} 円`;
    return /\\d+/.test(label) ? sum : 0;
}
""",
    "utf-8",
)
(proj / "src/pages/index.astro").write_text(
    """---
import Layout from '../layouts/Layout.astro';
const title = "ようこそ";
---
<!-- トップページ -->
<Layout title={title}>
  <main class="hero" id="top">
    <h1>{title}</h1>
    <a href="/about">About</a>
  </main>
</Layout>
<script>
  const n = 42;
  console.log(`n = ${n}`);
</script>
""",
    "utf-8",
)
(proj / "src/style.css").write_text(
    """/* 全体 */
:root { --accent: #ff6600; }
body > .hero:hover {
  color: var(--accent);
  margin: 0 auto !important;
  font-family: "Noto Sans", sans-serif;
}
@media (max-width: 600px) { .hero { padding: 8px; } }
""",
    "utf-8",
)
(proj / "notes.mdx").write_text("# 見出し\n\n本文の `code`\n", "utf-8")

data = work / "data"
# .astro は同梱プラグイン web が宣言する。その宣言だけを写す (言語サーバーなどは起動させない)
web = json.loads((ROOT / "plugins/web/plugin.json").read_text("utf-8"))
(data / "plugins" / "web").mkdir(parents=True)
(data / "plugins" / "web" / "plugin.json").write_text(
    json.dumps({"name": "web", "title": web["title"], "languages": web["languages"]}), "utf-8")
plugin = data / "plugins" / "mdx"
plugin.mkdir(parents=True)
(plugin / "plugin.json").write_text(
    json.dumps({"name": "mdx", "title": "MDX", "languages": [{"id": "mdx", "extensions": [".mdx"], "lexer": "markdown"}]}),
    "utf-8",
)

with App(exe, data, proj, shots=work) as app:
    app.wait("フォルダーが開く", lambda st: st.get("root") and st, 10)
    cases = [
        ("src/util.ts", "typescript", "ts"),
        ("src/pages/index.astro", "astro", "astro"),
        ("src/style.css", "css", "css"),
        ("package.json", "json", "json"),
        ("notes.mdx", "mdx", "mdx"),
    ]
    for rel, lang, shot in cases:
        app.open(proj / rel, 1, 0)
        s = app.wait(f"{rel} が前面", lambda st: st.get("active", "").replace("\\", "/").endswith(rel) and st, 10)
        c.ok(f"{rel} の言語 ID は {lang}", s.get("languageId") == lang, s.get("languageId"))
        app.shot(f"lang-{shot}")
    s = app.state()
    c.ok("プラグインの問題が出ていない", not any("mdx" in json.dumps(p, ensure_ascii=False) for p in s.get("problems", [])), s.get("problems"))

c.finish()
