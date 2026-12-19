// VTune の結果ビューアー (関数ごと、CPU 時間の長い順)。行をクリックすると、PrestoIDE のエディタでその行を開く。
// C++ からは {type:"result", ...} と {type:"colors", on} が届く。こちらからは {type:"ready"|"open"|"openVtune"|"colors"} を送る
import { html, render, useState, useMemo, useEffect } from './vendor/htm-preact.mjs';

const host = window.chrome && window.chrome.webview;
const send = (message) => host && host.postMessage(JSON.stringify(message));

const percent = (f) => (f * 100).toFixed(f > 0 && f < 0.001 ? 3 : 1) + '%';
const seconds = (s) => (s >= 10 ? s.toFixed(1) : s.toFixed(s >= 0.1 ? 2 : 3)) + ' 秒';
const baseName = (path) => path.slice(Math.max(path.lastIndexOf('\\'), path.lastIndexOf('/')) + 1);

const COLUMNS = [
  { key: 'name', label: '関数', width: 'auto' },
  { key: 'module', label: 'モジュール', width: '120px' },
  { key: 'seconds', label: 'CPU 時間', width: '92px', num: true },
  { key: 'fraction', label: '割合', width: '96px', num: true },
  { key: 'where', label: '一番重い行', width: '190px' },  // 狭いときは隠す (関数を開けば行が出る)
];

// 関数の「一番重い行」(ソースの分かる行があれば)
const hotRow = (f) => (f.rows.length ? f.rows[0] : null);

function Split({ data }) {
  if (!(data.total > 0)) return null;
  const part = (label, value, tip) => html`<span title=${tip}>${label} <b>${seconds(value)}</b> (${percent(value / data.total)})</span>`;
  const unknownShare = data.unknown / data.total;
  return html`<div>
    <div class="split">
      ${part('プロジェクトのファイル', data.project, 'ソースの行が分かり、プロジェクトのフォルダーの中にある')}
      ${part('プロジェクトの外のソース', data.outside, '標準ライブラリなど、ソースの行は分かるがプロジェクトの外')}
      ${part('ソースの行が分からない', data.unknown, 'デバッグ情報 (.pdb) のない DLL や OS の中など。関数名とモジュールは下の表に出ます')}
    </div>
    ${unknownShare >= 0.3 && html`<div class="notice">時間の ${percent(unknownShare)} は、ソースの行に結び付けられない処理です。関数名・モジュールごとの時間は、下の表で見られます。</div>`}
  </div>`;
}

function Row({ f, open, toggle }) {
  const hot = hotRow(f);
  return html`<tr class=${'fn' + (open ? ' open' : '') + (f.inProject ? ' mine' : '')} onClick=${toggle}>
      <td class="name" title=${f.name}><span class="caret">${f.rows.length ? '▶' : ''}</span>${f.name}</td>
      <td class="module" title=${f.module}>${f.module}</td>
      <td class="num">${seconds(f.seconds)}</td>
      <td class="num share"><span class="bar" style=${{ width: 'calc(' + Math.min(100, f.fraction * 100) + '% - 20px)' }}></span><span>${percent(f.fraction)}</span></td>
      <td class=${'where col-where' + (hot ? '' : ' none')}>${hot
        ? html`<a title=${hot.file + ':' + hot.line} onClick=${(e) => { e.stopPropagation(); send({ type: 'open', file: hot.file, line: hot.line }); }}>${baseName(hot.file)}:${hot.line}</a>`
        : 'ソースなし'}</td>
    </tr>
    ${open && f.rows.map((r) => html`<tr class="ln" key=${r.file + r.line} onClick=${() => send({ type: 'open', file: r.file, line: r.line })} title=${r.file + ':' + r.line}>
      <td class="name"><span class="no">${r.line}</span>${r.text}</td>
      <td></td>
      <td class="num">${seconds(r.seconds)}</td>
      <td class="num">${percent(r.fraction)}</td>
      <td class="where col-where">${baseName(r.file)}:${r.line}</td>
    </tr>`)}`;
}

function App() {
  const [data, setData] = useState(null);
  const [filter, setFilter] = useState('');
  const [module, setModule] = useState('');
  const [mineOnly, setMineOnly] = useState(false);
  const [sort, setSort] = useState({ key: 'seconds', dir: -1 });
  const [opened, setOpened] = useState({});
  const [colors, setColors] = useState(true);

  useEffect(() => {
    const onMessage = (e) => {
      const m = e.data;
      if (m && m.type === 'result') {
        setData(m);
        setColors(m.colors !== false);
        setOpened({});
      } else if (m && m.type === 'colors') {
        setColors(m.on !== false);
      }
    };
    host && host.addEventListener('message', onMessage);
    send({ type: 'ready' });
    return () => host && host.removeEventListener('message', onMessage);
  }, []);

  const modules = useMemo(() => (data ? [...new Set(data.functions.map((f) => f.module))].filter(Boolean).sort() : []), [data]);

  const list = useMemo(() => {
    if (!data) return [];
    const q = filter.trim().toLowerCase();
    const sel = data.functions.filter(
      (f) =>
        (!module || f.module === module) &&
        (!mineOnly || f.inProject) &&
        (!q || f.name.toLowerCase().includes(q) || f.module.toLowerCase().includes(q) || f.rows.some((r) => r.file.toLowerCase().includes(q))),
    );
    const value = (f) => (sort.key === 'where' ? (hotRow(f) ? baseName(hotRow(f).file) + ':' + String(hotRow(f).line).padStart(7, '0') : '') : f[sort.key]);
    return sel.sort((a, b) => {
      const x = value(a), y = value(b);
      return (x < y ? -1 : x > y ? 1 : 0) * sort.dir;
    });
  }, [data, filter, module, mineOnly, sort]);

  if (!data) return html`<div class="empty">結果を読み込んでいます…</div>`;

  const toggleColors = () => {
    const on = !colors;
    setColors(on);
    send({ type: 'colors', on });
  };
  const clickSort = (key) => setSort(sort.key === key ? { key, dir: -sort.dir } : { key, dir: key === 'name' || key === 'module' || key === 'where' ? 1 : -1 });

  return html`<header>
      <div class="title">
        <h1>${data.title}</h1>
        <span class="sub">${data.analysis} · 全体の CPU 時間 ${seconds(data.total)} · ${data.functions.length} 個の関数</span>
      </div>
      <${Split} data=${data} />
      <div class="tools">
        <input type="search" placeholder="関数・モジュール・ファイルで絞り込む" value=${filter} onInput=${(e) => setFilter(e.target.value)} />
        <select value=${module} onChange=${(e) => setModule(e.target.value)}>
          <option value="">すべてのモジュール</option>
          ${modules.map((m) => html`<option value=${m}>${m}</option>`)}
        </select>
        <label><input type="checkbox" checked=${mineOnly} onChange=${(e) => setMineOnly(e.target.checked)} />プロジェクトのファイルがある関数だけ</label>
        <span class="spacer"></span>
        <button class=${'btn' + (colors ? ' on' : '')} onClick=${toggleColors} title="エディタの重い行の背景に、CPU 時間の色を付ける">エディタの行に色を付ける</button>
        <button class="btn" onClick=${() => send({ type: 'openVtune' })} title="この結果を VTune の画面で開く">VTune で開く</button>
      </div>
    </header>
    <main>
      <table>
        <colgroup>${COLUMNS.map((c) => html`<col class=${'col-' + c.key} style=${{ width: c.width }} />`)}</colgroup>
        <thead><tr>${COLUMNS.map((c) => html`<th class=${(c.num ? 'num ' : '') + 'col-' + c.key} onClick=${() => clickSort(c.key)}>${c.label}${sort.key === c.key && html`<span class="arrow">${sort.dir < 0 ? '▼' : '▲'}</span>`}</th>`)}</tr></thead>
        <tbody>
          ${list.map((f) => html`<${Row} key=${f.module + '|' + f.name} f=${f} open=${!!opened[f.module + '|' + f.name]} toggle=${() => { const k = f.module + '|' + f.name; setOpened({ ...opened, [k]: !opened[k] }); }} />`)}
        </tbody>
      </table>
      ${list.length === 0 && html`<div class="empty">条件に合う関数がありません</div>`}
    </main>`;
}

render(html`<${App} />`, document.getElementById('app'));
