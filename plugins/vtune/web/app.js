// VTune の結果ビューアー (関数ごと、CPU 時間の長い順)。行をクリックすると、PrestoIDE のエディタでその行を開く。
// C++ からは {type:"result", title, analysis, summary, functions, ...} が届く (関数の表が取れない解析では functions が空)。こちらからは {type:"ready"|"open"|"openVtune"} を送る
import { html, render, useState, useMemo, useEffect } from './vendor/htm-preact.mjs';

const host = window.chrome && window.chrome.webview;
const send = (message) => host && host.postMessage(JSON.stringify(message));

const percent = (f) => (f * 100).toFixed(f > 0 && f < 0.001 ? 3 : 1) + '%';
let counting = false;  // Anomaly Detection など、時間でなくイベントの回数で出す結果
const seconds = (s) => (counting ? Math.round(s).toLocaleString() : (s >= 10 ? s.toFixed(1) : s.toFixed(s >= 0.1 ? 2 : 3)) + ' 秒');
const baseName = (path) => path.slice(Math.max(path.lastIndexOf('\\'), path.lastIndexOf('/')) + 1);

// エディタの行の色と同じ段階 (vtune_logic.h の heatColor)。重い行の棒に使い、画面とエディタの色を対応させる
function heatColor(share) {
  const level = Math.min(10, Math.max(1, Math.ceil(Math.sqrt(share) * 10)));
  const t = (level - 1) / 9;
  const lerp = (a, b) => Math.round(a + (b - a) * t);
  return `rgb(${lerp(0xc2, 0xd6)}, ${lerp(0x9a, 0x45)}, ${lerp(0x2f, 0x2c)})`;
}

const COLUMNS = [
  { key: 'name', label: '関数', width: 'auto' },
  { key: 'module', label: 'モジュール', width: '120px' },
  { key: 'seconds', label: 'CPU 時間', width: '92px', num: true },
  { key: 'wait', label: '待ち時間', width: '92px', num: true, optional: true },  // Threading など、待ち時間がある結果だけ
  { key: 'fraction', label: '割合', width: '96px', num: true },
  { key: 'where', label: '重い行', width: '190px' },  // 狭いときは隠す (関数を開けば行が出る)
];

const hotRow = (f) => (f.rows.length ? f.rows[0] : null);
const onActivate = (fn) => (e) => {
  if (e.key === 'Enter' || e.key === ' ') {
    e.preventDefault();
    fn();
  }
};

const IconExternal = () => html`<svg viewBox="0 0 16 16" aria-hidden="true"><path d="M9 2.5h4.5V7M13.5 2.5 7 9M12 9.5v3a1 1 0 0 1-1 1H3.5a1 1 0 0 1-1-1V5a1 1 0 0 1 1-1h3" /></svg>`;

// 全体を 3 つに分けた内訳 (1 本の棒と凡例)
function Split({ data }) {
  if (!(data.total > 0)) return null;
  const parts = [
    { cls: 'project', label: 'プロジェクト内', value: data.project, tip: 'プロジェクトのフォルダーにあるソース' },
    { cls: 'outside', label: 'プロジェクト外', value: data.outside, tip: '標準ライブラリなど、フォルダーの外にあるソース' },
    { cls: 'none', label: 'ソース不明', value: data.unknown, tip: '.pdb のない DLL や OS の中など。関数名は下の表にあります' },
  ];
  return html`<div class="split">
    <div class="meter" role="img" aria-label="全体の内訳">
      ${parts.map((p) => p.value > 0 && html`<span class=${p.cls} style=${{ flex: p.value + ' 1 0' }} title=${p.label + ' ' + percent(p.value / data.total)}></span>`)}
    </div>
    <div class="legend">
      ${parts.map((p) => html`<span class=${p.cls} title=${p.tip}><i></i>${p.label} <b class="num">${seconds(p.value)}</b> <span class="num">(${percent(p.value / data.total)})</span></span>`)}
    </div>
  </div>`;
}

// 概要: VTune の summary をそのまま、見出し (深さ 0) ごとの節にする。1 列目が名前、2 列目が値、残りは説明
function Summary({ rows }) {
  const sections = [];
  for (const r of rows) {
    if (r.level === 0 || !sections.length) sections.push({ head: r, rows: [] });
    else sections[sections.length - 1].rows.push(r);
  }
  const Line = ({ r, level }) => html`<div class=${'srow lv' + level} style=${{ '--depth': Math.max(0, level - 1) }}>
    <span class="sname" title=${r.cells[0]}>${r.cells[0]}</span>
    ${r.cells.length > 1 && html`<span class="sval num">${r.cells[1]}</span>`}
    ${r.cells.slice(2).map((c) => html`<span class="snote" title=${c}>${c}</span>`)}
  </div>`;
  return html`<div class="summary">
    ${sections.map((s) => {
      const body = s.rows.map((r) => html`<${Line} r=${r} level=${r.level} />`);
      const quiet = /Collection and Platform Info/i.test(s.head.cells[0]);  // 実行環境の情報。最初は畳む
      return quiet
        ? html`<details class="sec"><summary><${Line} r=${s.head} level=${0} /></summary>${body}</details>`
        : html`<section class="sec"><${Line} r=${s.head} level=${0} />${body}</section>`;
    })}
  </div>`;
}

function Row({ f, open, toggle, topLine, showWait }) {
  const hot = hotRow(f);
  return html`<tr class=${'fn' + (open ? ' open' : '') + (f.inProject ? ' mine' : '') + (f.rows.length ? '' : ' leaf')} tabindex="0" aria-expanded=${f.rows.length ? String(open) : undefined}
        onClick=${toggle} onKeyDown=${onActivate(toggle)}>
      <td class="name" title=${f.name}><span class="caret"></span>${f.name}</td>
      <td class="module" title=${f.module}>${f.module}</td>
      <td class="num">${f.seconds > 0 ? seconds(f.seconds) : '—'}</td>
      ${showWait && html`<td class="num">${f.wait > 0 ? seconds(f.wait) : '—'}</td>`}
      <td class="num share"><span>${percent(f.fraction)}</span><span class="bar"><i style=${{ width: Math.max(f.fraction > 0 ? 2 : 0, Math.min(100, f.fraction * 100)) + '%' }}></i></span></td>
      <td class=${'where col-where' + (hot ? '' : ' none')}>${hot
        ? html`<a title=${hot.file + ':' + hot.line} onClick=${(e) => { e.stopPropagation(); send({ type: 'open', file: hot.file, line: hot.line }); }}>${baseName(hot.file)}:${hot.line}</a>`
        : '—'}</td>
    </tr>
    ${open && f.rows.map((r) => {
      const go = () => send({ type: 'open', file: r.file, line: r.line });
      return html`<tr class="ln" key=${r.file + r.line} tabindex="0" onClick=${go} onKeyDown=${onActivate(go)} title=${r.file + ':' + r.line + ' を開く'}>
      <td class="name"><span class="no">${r.line}</span>${r.text}</td>
      <td></td>
      <td class="num">${seconds(r.seconds)}</td>
      ${showWait && html`<td></td>`}
      <td class="num share"><span>${percent(r.fraction)}</span><span class="bar"><i style=${{ width: Math.max(2, Math.min(100, (r.seconds / topLine) * 100)) + '%', background: heatColor(r.seconds / topLine) }}></i></span></td>
      <td class="where col-where">${baseName(r.file)}:${r.line}</td>
    </tr>`;
    })}`;
}

function App() {
  const [data, setData] = useState(null);
  const [tab, setTab] = useState('functions');
  const [filter, setFilter] = useState('');
  const [module, setModule] = useState('');
  const [mineOnly, setMineOnly] = useState(false);
  const [sort, setSort] = useState({ key: 'seconds', dir: -1 });
  const [opened, setOpened] = useState({});

  useEffect(() => {
    const onMessage = (e) => {
      const m = e.data;
      if (m && m.type === 'result') {
        counting = !!m.unit;
        setData(m);
        setTab(m.functions.length ? 'functions' : 'summary');
        setOpened({});
      }
    };
    host && host.addEventListener('message', onMessage);
    send({ type: 'ready' });
    return () => host && host.removeEventListener('message', onMessage);
  }, []);

  const modules = useMemo(() => (data ? [...new Set(data.functions.map((f) => f.module))].filter(Boolean).sort() : []), [data]);
  const topLine = useMemo(() => (data ? Math.max(1e-9, ...data.functions.flatMap((f) => f.rows.map((r) => r.seconds))) : 1), [data]);
  const showWait = useMemo(() => !!data && data.functions.some((f) => f.wait > 0), [data]);
  const columns = COLUMNS.filter((c) => !c.optional || showWait).map((c) => (c.key === 'seconds' && data && data.unit ? { ...c, label: 'イベント数', width: '130px' } : c));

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

  if (!data) return html`<div class="empty"><b>読み込み中…</b></div>`;

  const clickSort = (key) => setSort(sort.key === key ? { key, dir: -sort.dir } : { key, dir: key === 'name' || key === 'module' || key === 'where' ? 1 : -1 });
  const hasFunctions = data.functions.length > 0;
  const hasSummary = data.summary.length > 0;
  const sub = [data.analysis, hasFunctions && data.total > 0 ? (data.unit ? data.unit + ' ' : 'CPU 時間 ') + seconds(data.total) : '', hasFunctions ? '関数 ' + data.functions.length + ' 個' : ''].filter(Boolean).join(' · ');
  const TabButton = ({ id, label }) => html`<button class="tab" role="tab" aria-selected=${String(tab === id)} onClick=${() => setTab(id)}>${label}</button>`;

  return html`<header>
      <div class="title">
        <h1>${data.title}</h1>
        <span class="sub">${sub}</span>
      </div>
      ${hasFunctions && hasSummary && html`<div class="tabs" role="tablist"><${TabButton} id="functions" label="関数" /><${TabButton} id="summary" label="概要" /></div>`}
      ${tab === 'functions' && hasFunctions && html`<${Split} data=${data} />`}
      <div class="tools">
        ${tab === 'functions' && hasFunctions && html`
          <input type="search" aria-label="絞り込み" placeholder="絞り込み (関数・モジュール・ファイル)" value=${filter} onInput=${(e) => setFilter(e.target.value)} />
          <select aria-label="モジュール" value=${module} onChange=${(e) => setModule(e.target.value)}>
            <option value="">すべてのモジュール</option>
            ${modules.map((m) => html`<option value=${m}>${m}</option>`)}
          </select>
          <label><input type="checkbox" checked=${mineOnly} onChange=${(e) => setMineOnly(e.target.checked)} />プロジェクト内の関数だけ</label>`}
        <span class="spacer"></span>
        <button class="btn" onClick=${() => send({ type: 'openVtune' })} title="この結果を VTune で開きます">VTune で開く<${IconExternal} /></button>
      </div>
    </header>
    <main>
      ${tab === 'summary' && hasSummary && html`<${Summary} rows=${data.summary} />`}
      ${tab === 'summary' && !hasSummary && html`<div class="empty"><b>概要を取り出せませんでした</b>「VTune で開く」で、VTune の画面で見てください。</div>`}
      ${tab === 'functions' && html`<table>
        <colgroup>${columns.map((c) => html`<col class=${'col-' + c.key} style=${{ width: c.width }} />`)}</colgroup>
        <thead><tr>${columns.map((c) => html`<th class=${(c.num ? 'num ' : '') + 'col-' + c.key} tabindex="0" aria-sort=${sort.key === c.key ? (sort.dir < 0 ? 'descending' : 'ascending') : undefined}
            onClick=${() => clickSort(c.key)} onKeyDown=${onActivate(() => clickSort(c.key))}>${c.label}${sort.key === c.key && html`<span class="sort"></span>`}</th>`)}</tr></thead>
        <tbody>
          ${list.map((f) => { const k = f.module + '|' + f.name; return html`<${Row} key=${k} f=${f} topLine=${topLine} showWait=${showWait} open=${!!opened[k]} toggle=${() => setOpened({ ...opened, [k]: !opened[k] })} />`; })}
        </tbody>
      </table>`}
      ${tab === 'functions' && list.length === 0 && html`<div class="empty"><b>該当する関数がありません</b>絞り込みを変えてください。</div>`}
    </main>`;
}

render(html`<${App} />`, document.getElementById('app'));
