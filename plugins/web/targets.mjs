// PrestoIDE の同梱プラグイン web: package.json の scripts を「実行の対象」として返す。
// 標準入力から JSON-RPC の要求 (presto/listTargets) を 1 つ読み、答えを書いて終わる。依存なし。
import { existsSync, readFileSync } from "node:fs";
import { join } from "node:path";

function readRequest() {
  const input = readFileSync(0);
  const text = input.toString("latin1");
  const head = text.indexOf("\r\n\r\n");
  if (head < 0) return null;
  const m = /content-length:\s*(\d+)/i.exec(text.slice(0, head));
  if (!m) return null;
  const body = input.subarray(head + 4, head + 4 + Number(m[1]));
  return JSON.parse(body.toString("utf8"));
}

function reply(id, result) {
  const body = Buffer.from(JSON.stringify({ jsonrpc: "2.0", id, result }), "utf8");
  process.stdout.write(`Content-Length: ${body.length}\r\n\r\n`);
  process.stdout.write(body);
}

// ロックファイルで道具を決める。Windows では .cmd を直接指す (CreateProcess は .cmd を探さない)
function packageManager(folder) {
  if (existsSync(join(folder, "pnpm-lock.yaml"))) return { exe: "pnpm.cmd", run: ["run"] };
  if (existsSync(join(folder, "yarn.lock"))) return { exe: "yarn.cmd", run: ["run"] };
  if (existsSync(join(folder, "bun.lockb")) || existsSync(join(folder, "bun.lock"))) return { exe: "bun.exe", run: ["run"] };
  return { exe: "npm.cmd", run: ["run"] };
}

// npm.cmd などは中で node を呼ぶ。node が PATH になくても（emsdk の node など）動くよう、起動役を通す
const LAUNCHER = "{plugin}/bin/node-launch.exe";

const SERVE = /^(dev|start|serve|preview|watch)(:|$)/;
const BUILD = /^(build|compile|check|typecheck|lint|test)(:|$)/;

// tsc (pretty と普通)、astro check、vite / astro build の場所の行。
// 場所の行には内容がない。内容はその前 (Astro は「Location:」の行を挟む) にあるので、5 行前まで遡る
const PROBLEMS = [
  { regex: "^(.+?\\.[cm]?[jt]sx?|.+?\\.astro|.+?\\.vue|.+?\\.svelte):(\\d+):(\\d+) - (error|warning) (?:TS\\d+: )?(.*)$", file: 1, line: 2, col: 3, severity: 4, message: 5 },
  { regex: "^(.+?)\\((\\d+),(\\d+)\\): (error|warning) (?:TS\\d+: )?(.*)$", file: 1, line: 2, col: 3, severity: 4, message: 5 },
  { regex: "^\\s*(?:Location:\\s*|file:\\s*)?((?:[A-Za-z]:)?[^\\s:*?\"<>|]+\\.(?:astro|[cm]?[jt]sx?|vue|svelte|css|scss|less)):(\\d+):(\\d+)\\s*$", file: 1, line: 2, col: 3,
    messageBefore: 5, messageSkip: "^(Location:|Stack trace:)$" },
];
const URL = "Local\\S*\\s+(https?://\\S+)";

function targets(folder) {
  const pkgPath = join(folder, "package.json");
  if (!existsSync(pkgPath)) return [];
  const pkg = JSON.parse(readFileSync(pkgPath, "utf8"));
  const pm = packageManager(folder);
  return Object.keys(pkg.scripts ?? {}).map((name) => {
    const kind = SERVE.test(name) ? "serve" : BUILD.test(name) ? "build" : "run";
    const target = { name, kind, command: [LAUNCHER, "--run", pm.exe, ...pm.run, name], cwd: folder, problems: PROBLEMS };
    if (kind === "serve") target.url = URL;
    if (pm.exe !== "bun.exe") {
      target.debug = {
        type: "pwa-node", request: "launch", name,
        runtimeExecutable: pm.exe.replace(/\.cmd$/, ""), runtimeArgs: [...pm.run, name],
        cwd: folder, console: "internalConsole", outputCapture: "std", autoAttachChildProcesses: true,
      };
    }
    return target;
  });
}

const req = readRequest();
if (req && req.method === "presto/listTargets") {
  try {
    reply(req.id, targets(req.params?.folder ?? process.cwd()));
  } catch (e) {
    const body = Buffer.from(JSON.stringify({ jsonrpc: "2.0", id: req.id, error: { code: -32603, message: String(e?.message ?? e) } }), "utf8");
    process.stdout.write(`Content-Length: ${body.length}\r\n\r\n`);
    process.stdout.write(body);
  }
}
