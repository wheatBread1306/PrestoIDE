// VTune の結果画面 (ファイルごと、CPU 時間の長い順)。行をクリックすると、PrestoIDE のエディタでその行を開く。
// C++ からは {type:"result", ...} が届く。こちらからは {type:"ready"|"open"|"openVtune"|"colors"} を送る
import { html, render, useState, useMemo, useEffect } from './vendor/htm-preact.mjs';

const host = window.chrome && window.chrome.webview;
const send = (message) => host && host.postMessage(JSON.stringify(message));

// エディタの行の色と同じ段階 (濃いほど CPU 時間が長い)。vtune_logic.h の heatColor と同じ
function levelColor(share) {
  const level = Math.min(10, Math.max(1, Math.ceil(Math.sqrt(share) * 10)));
  const t = (level - 1) / 9;
  const lerp = (a, b) => Math.round(a + (b - a) * t);
  return `rgb(${lerp(0x4a, 0x9a)}, ${lerp(0x3e, 0x30)}, ${lerp(0x22, 0x24)})`;
}

const percent = (f) => (f * 100).toFixed(1) + '%';
const seconds = (s) => s.toFixed(2) + ' 秒';

function Row({ file, row, top }) {
  return html`<div class="row" title=${file.path + ':' + row.line} onClick=${() => send({ type: 'open', file: file.path, line: row.line })}>
    <span class="swatch" style=${{ background: levelColor(row.seconds / top) }}></span>
    <span class="ln">${row.line}</span>
    <span class="src">${row.text}</span>
    <span class="num">${percent(row.fraction)}</span>
    <span class="num muted">${seconds(row.seconds)}</span>
  </div>`;
}

function File({ file, open, toggle, maxFile, top }) {
  return html`<div class=${'file' + (open ? ' open' : '')}>
    <div class="file-head" onClick=${toggle} title=${file.path}>
      <span class="arrow">▶</span>
      <span class="name">${file.name}<small>${file.dir}</small></span>
      <span class="num">${percent(file.fraction)}</span>
      <span class="num muted">${seconds(file.seconds)}</span>
      <span class="bar" style=${{ width: (file.seconds / maxFile) * 100 + '%' }}></span>
    </div>
    ${open && file.rows.map((row) => html`<${Row} key=${row.line} file=${file} row=${row} top=${top} />`)}
    ${open && file.more > 0 && html`<div class="more">ほか ${file.more} 行は表示していません</div>`}
  </div>`;
}

// 全体の内訳。一覧に出るのはプロジェクトのファイルだけなので、残りがどこへ行ったかを見せる
function Split({ data }) {
  if (!(data.total > 0)) return null;
  const part = (label, value, title) => html`<span title=${title}>${label} ${seconds(value)} (${percent(value / data.total)})</span>`;
  const mostlyUnknown = data.unknown / data.total >= 0.3;
  return html`<div class="split">
    ${part('プロジェクトのファイル', data.project, '下の一覧に出るもの')}
    ${part('プロジェクトの外', data.outside, '標準ライブラリなど。一覧には出しません')}
    ${part('ソースの行が分からない処理', data.unknown, 'デバッグ情報 (.pdb) のない DLL や OS の中など、ソースの行に結び付けられない時間')}
    ${mostlyUnknown && html`<div class="hint">時間の多くが、ソースの行に結び付けられない処理です。「VTune で開く」と、関数ごとに見られます。</div>`}
  </div>`;
}

function App() {
  const [data, setData] = useState(null);
  const [filter, setFilter] = useState('');
  const [closed, setClosed] = useState({});  // ファイルの path → 閉じている
  const [colors, setColors] = useState(true);

  useEffect(() => {
    const onMessage = (e) => {
      const m = e.data;
      if (m && m.type === 'result') {
        setData(m);
        setColors(m.colors !== false);
        setClosed({});
      } else if (m && m.type === 'colors') {
        setColors(m.on !== false);
      }
    };
    host && host.addEventListener('message', onMessage);
    send({ type: 'ready' });
    return () => host && host.removeEventListener('message', onMessage);
  }, []);

  const files = useMemo(() => {
    if (!data) return [];
    const q = filter.trim().toLowerCase();
    return (data.files || [])
      .map((f) => {
        const rel = f.display || f.path;
        const slash = Math.max(rel.lastIndexOf('\\'), rel.lastIndexOf('/'));
        return { ...f, name: rel.slice(slash + 1), dir: slash >= 0 ? rel.slice(0, slash) : '' };
      })
      .filter((f) => !q || f.path.toLowerCase().includes(q));
  }, [data, filter]);

  if (!data) return html`<div class="empty">結果を読み込んでいます…</div>`;

  const top = Math.max(0, ...files.flatMap((f) => f.rows.map((r) => r.seconds)), 1e-9);
  const maxFile = Math.max(...files.map((f) => f.seconds), 1e-9);
  const toggleColors = () => {
    const on = !colors;
    setColors(on);
    send({ type: 'colors', on });
  };

  return html`<header>
      <div class="title">
        <h1>${data.title}</h1>
        <span class="sub">${data.analysis} · 全体の CPU 時間 ${seconds(data.total)}</span>
      </div>
      <${Split} data=${data} />
      <div class="tools">
        <input type="search" placeholder="ファイルを絞り込む" value=${filter} onInput=${(e) => setFilter(e.target.value)} />
        <button class=${'btn' + (colors ? ' on' : '')} onClick=${toggleColors} title="エディタの行の背景に、CPU 時間の色を付ける">エディタの行に色を付ける</button>
        <button class="btn" onClick=${() => send({ type: 'openVtune' })} title="この結果を VTune の画面で開く">VTune で開く</button>
      </div>
    </header>
    <main>
      ${data.message && html`<div class="empty">${data.message}</div>`}
      ${!data.message && files.length === 0 && html`<div class="empty">${filter ? '条件に合うファイルがありません' : '表示する行がありません'}</div>`}
      ${files.map((f) => html`<${File} key=${f.path} file=${f} open=${!closed[f.path]} maxFile=${maxFile} top=${top}
          toggle=${() => setClosed({ ...closed, [f.path]: !closed[f.path] })} />`)}
    </main>`;
}

render(html`<${App} />`, document.getElementById('app'));
