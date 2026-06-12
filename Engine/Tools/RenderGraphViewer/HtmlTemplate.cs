namespace Zen.Tools.RenderGraphViewer;

/// <summary>
/// 自己完結なHTMLテンプレート。__RENDER_GRAPH_JSON__ がJSON本体に置換される。
/// レイアウト(座標)はすべてこの中のJavaScriptが計算し、ノードはドラッグで自由に動かせる。
/// </summary>
internal static class HtmlTemplate
{
    public const string Text = """
<!DOCTYPE html>
<html lang="ja">
<head>
<meta charset="utf-8">
<title>RenderGraph Viewer</title>
<style>
  body { margin:0; font-family:'Segoe UI', sans-serif; background:#1e1e1e; color:#ddd; display:flex; height:100vh; }
  #graph { flex:1; overflow:auto; position:relative; }
  #side { width:380px; border-left:1px solid #444; padding:12px; overflow:auto; background:#252526; }
  h2 { font-size:12px; margin:12px 0 4px; color:#9cdcfe; border-bottom:1px solid #444; }
  pre { font-size:11px; white-space:pre-wrap; word-break:break-all; background:#1b1b1b; padding:6px; border-radius:4px; }
  svg { user-select:none; touch-action:none; }

  /* パスノード: ヘッダーバー付きの角ばったカード */
  .node { cursor:grab; }
  .node:active { cursor:grabbing; }
  .pass .body { fill:#2b2b30; stroke:#6ca6e8; stroke-width:1.5; rx:4; }
  .pass .header { fill:#3878c8; rx:4; }
  .pass.compute .body { stroke:#b07ce8; }
  .pass.compute .header { fill:#8a4fd0; }
  .pass.culled .body { fill:#2a2a2a; stroke:#555; stroke-dasharray:5 3; }
  .pass.culled .header { fill:#555; }
  .pass .title { fill:#fff; font-size:12px; font-weight:600; pointer-events:none; }
  .pass .badge { fill:#cfe3ff; font-size:9px; font-weight:700; letter-spacing:1px; pointer-events:none; }
  .pass .sub { fill:#9aa; font-size:9.5px; pointer-events:none; }
  .pass .gpu { fill:#8fd48f; font-size:10px; font-weight:600; pointer-events:none; }

  /* リソースノード: 丸い形状で色系統も変える */
  .res .body { fill:#243524; stroke:#7cba7c; stroke-width:1.5; }
  .res.buffer .body { fill:#332c1d; stroke:#c8a23c; }
  .res.imported .body { fill:#2e2e2e; stroke:#999; stroke-dasharray:6 3; }
  .res .title { fill:#e8f5e8; font-size:11.5px; font-weight:600; pointer-events:none; }
  .res .badge-bg { rx:8; }
  .res .badge { font-size:9px; font-weight:700; letter-spacing:1px; pointer-events:none; }
  .res .sub { fill:#9aa; font-size:9.5px; pointer-events:none; }

  .edge-read { stroke:#4fc1ff; fill:none; stroke-width:1.6; }
  .edge-write { stroke:#ffab40; fill:none; stroke-width:1.6; }
  .edge-sync { stroke:#f55; fill:none; stroke-width:1.8; stroke-dasharray:7 4; }
  .edge-label { font-size:9px; fill:#888; pointer-events:none; }
  .selected .body { stroke:#fff !important; stroke-width:3 !important; }
  .lane-label { fill:#666; font-size:10px; letter-spacing:2px; }
  .lane-line { stroke:#333; stroke-dasharray:2 6; }

  /* 凡例 */
  #legend { position:sticky; top:0; left:0; background:rgba(30,30,30,.92); border-bottom:1px solid #444;
            padding:6px 12px; font-size:11px; display:flex; gap:18px; align-items:center; z-index:10; }
  .lg { display:flex; gap:6px; align-items:center; }
  .sw { width:22px; height:13px; display:inline-block; border-radius:3px; }
  .lgline { width:26px; height:0; border-top:2px solid; display:inline-block; }

  table { font-size:11px; border-collapse:collapse; width:100%; }
  td, th { border:1px solid #444; padding:3px 5px; text-align:left; }
  th { color:#9cdcfe; }
  .tag { display:inline-block; padding:1px 6px; border-radius:8px; font-size:10px; margin-right:4px; }
  .tag.discard { background:#7a3030; }
  .tag.split { background:#306a7a; }
  .hint { color:#777; font-size:10.5px; margin:4px 12px; }
</style>
</head>
<body>
<div id="graph">
  <div id="legend">
    <b style="color:#9cdcfe">RenderGraph</b>
    <span class="lg"><span class="sw" style="background:#3878c8"></span>パス (Graphics)</span>
    <span class="lg"><span class="sw" style="background:#8a4fd0"></span>パス (Compute/Async)</span>
    <span class="lg"><span class="sw" style="background:#243524; border:1.5px solid #7cba7c; border-radius:10px"></span>テクスチャ</span>
    <span class="lg"><span class="sw" style="background:#332c1d; border:1.5px solid #c8a23c; border-radius:10px"></span>バッファ</span>
    <span class="lg"><span class="lgline" style="border-color:#ffab40"></span>write</span>
    <span class="lg"><span class="lgline" style="border-color:#4fc1ff"></span>read</span>
    <span class="lg"><span class="lgline" style="border-color:#f55; border-top-style:dashed"></span>キュー同期</span>
  </div>
  <div class="hint">ノードはドラッグで移動できます。クリックで詳細を表示します。</div>
  <svg id="svg"></svg>
</div>
<div id="side">
  <h2>概要</h2><div id="summary"></div>
  <h2>選択中の詳細</h2><div id="detail">パスまたはリソースをクリックしてください。</div>
  <h2>キュー同期 (queueSyncs)</h2><div id="syncs"></div>
  <h2>Raw JSON</h2><details><summary>表示</summary><pre id="raw"></pre></details>
</div>
<script>
const GRAPH = __RENDER_GRAPH_JSON__;

const SVGNS = 'http://www.w3.org/2000/svg';
const svg = document.getElementById('svg');

const PASS_W = 180, PASS_H = 74, RES_W = 190, RES_H = 50;
const COL_GAP = 60, LANE_G = 90, LANE_C = 230, RES_Y0 = 380, RES_ROW_H = 78;
const colX = i => 60 + i * (PASS_W + COL_GAP);

const passIndex = {}; GRAPH.passes.forEach((p, i) => passIndex[p.id] = i);
const resById = {}; GRAPH.resources.forEach(r => resById[r.id] = r);
const lifetimeByRes = {}; (GRAPH.lifetimes || []).forEach(l => lifetimeByRes[l.resource] = l);
const aliasByRes = {}; (GRAPH.aliases || []).forEach(a => aliasByRes[a.resource] = a);
// GPU時間はパスの表示名で対応付ける(計測はMaxFramesInFlight前のフレームのもの)。
const timingByName = {}; (GRAPH.gpuTimings || []).forEach(t => timingByName[t.name] = t);

// エイリアスグループ(同一ヒープで範囲が重なるものを同じ色のチップにする)
const aliasGroups = {};
{
  const entries = GRAPH.aliases || [];
  const parent = entries.map((_, i) => i);
  const find = i => parent[i] === i ? i : (parent[i] = find(parent[i]));
  for (let i = 0; i < entries.length; ++i)
    for (let j = i + 1; j < entries.length; ++j) {
      const a = entries[i], b = entries[j];
      if (a.heap === b.heap && a.offset < b.offset + b.size && b.offset < a.offset + a.size)
        parent[find(i)] = find(j);
    }
  entries.forEach((e, i) => aliasGroups[e.resource] = find(i));
}
const groupColor = g => `hsl(${(g * 67) % 360} 65% 45%)`;

function el(tag, attrs, parent) {
  const e = document.createElementNS(SVGNS, tag);
  for (const k in attrs) e.setAttribute(k, attrs[k]);
  (parent || svg).appendChild(e);
  return e;
}

// 矢印マーカー
const defs = el('defs', {});
for (const [id, color] of [['arrR', '#4fc1ff'], ['arrW', '#ffab40'], ['arrS', '#f55']]) {
  const m = el('marker', { id, viewBox: '0 0 10 10', refX: 9, refY: 5, markerWidth: 7.5, markerHeight: 7.5, orient: 'auto-start-reverse' }, defs);
  el('path', { d: 'M0,0 L10,5 L0,10 z', fill: color }, m);
}

// レーンガイド
const laneLayer = el('g', {});
const edgeLayer = el('g', {});
const nodeLayer = el('g', {});

// ノード管理(ドラッグ対応のため、位置とDOMをまとめて保持する)
const nodes = {}; // id -> { x, y, w, h, group, shapes:[{el, dx, dy}], texts:[{el, dx, dy}] }

function registerNode(id, x, y, w, h, group) {
  nodes[id] = { x, y, w, h, group, parts: [] };
  return nodes[id];
}
function addPart(node, element, dx, dy, isText) {
  node.parts.push({ element, dx, dy, isText });
}
function moveNode(node, x, y) {
  node.x = x; node.y = y;
  for (const part of node.parts) {
    if (part.isText) {
      part.element.setAttribute('x', x + part.dx);
      part.element.setAttribute('y', y + part.dy);
    } else {
      part.element.setAttribute('x', x + part.dx);
      part.element.setAttribute('y', y + part.dy);
    }
  }
  updateEdges();
}

// パスノード生成
GRAPH.passes.forEach((p, i) => {
  const x = colX(i), y = p.queue === 'Compute' ? LANE_C : LANE_G;
  const cls = 'node pass' + (p.queue === 'Compute' ? ' compute' : '') + (p.culled ? ' culled' : '');
  const g = el('g', { class: cls, id: 'node-' + p.id }, nodeLayer);
  const node = registerNode(p.id, x, y, PASS_W, PASS_H, g);

  const body = el('rect', { class: 'body', x, y, width: PASS_W, height: PASS_H }, g);
  addPart(node, body, 0, 0, false);
  const header = el('rect', { class: 'header', x, y, width: PASS_W, height: 17 }, g);
  addPart(node, header, 0, 0, false);

  const badge = el('text', { class: 'badge', x: x + 7, y: y + 12.5 }, g);
  badge.textContent = 'PASS / ' + (p.queue === 'Compute' ? 'COMPUTE' : 'GRAPHICS') + (p.async ? ' (ASYNC)' : '');
  addPart(node, badge, 7, 12.5, true);

  const title = el('text', { class: 'title', x: x + 8, y: y + 34 }, g);
  title.textContent = p.name + (p.culled ? ' (culled)' : '');
  addPart(node, title, 8, 34, true);

  const sub = el('text', { class: 'sub', x: x + 8, y: y + 49 }, g);
  sub.textContent = p.id + ' / ' + p.type + ' / ' + (p.batch || '-');
  addPart(node, sub, 8, 49, true);

  const timing = timingByName[p.name];
  const gpuText = el('text', { class: 'gpu', x: x + 8, y: y + 65 }, g);
  gpuText.textContent = timing ? `GPU: ${timing.milliseconds.toFixed(3)} ms` : 'GPU: ---';
  addPart(node, gpuText, 8, 65, true);

  makeInteractive(g, node, () => select(p.id, passDetail(p)));
});

// リソースノード生成(丸い形状 + TEX/BUFバッジ)
{
  let row = 0;
  GRAPH.resources.forEach(r => {
    const lt = lifetimeByRes[r.id];
    if (!lt && !(GRAPH.edges || []).some(e => e.from === r.id || e.to === r.id)) return;

    // 初期位置: 使用区間の中央の下に置く。
    let x = 60;
    if (lt) {
      const c0 = passIndex[lt.firstUsePass], c1 = passIndex[lt.lastUsePass];
      x = (colX(c0) + colX(c1) + PASS_W) / 2 - RES_W / 2;
    }
    const y = RES_Y0 + row * RES_ROW_H;
    ++row;

    const isBuffer = r.kind === 'buffer';
    const cls = 'node res' + (isBuffer ? ' buffer' : '') + (r.imported ? ' imported' : '');
    const g = el('g', { class: cls, id: 'node-' + r.id }, nodeLayer);
    const node = registerNode(r.id, x, y, RES_W, RES_H, g);

    const body = el('rect', { class: 'body', x, y, width: RES_W, height: RES_H, rx: RES_H / 2 }, g);
    addPart(node, body, 0, 0, false);

    // 種別バッジ
    const badgeColor = r.imported ? '#777' : (isBuffer ? '#c8a23c' : '#5a9a5a');
    const badgeBg = el('rect', { class: 'badge-bg', x: x + 12, y: y + 8, width: 38, height: 14, fill: badgeColor }, g);
    addPart(node, badgeBg, 12, 8, false);
    const badge = el('text', { class: 'badge', x: x + 17, y: y + 19, fill: '#111' }, g);
    badge.textContent = isBuffer ? 'BUF' : 'TEX';
    addPart(node, badge, 17, 19, true);

    // エイリアスチップ(メモリを共有しているもの同士が同色になる)
    const alias = aliasByRes[r.id];
    if (alias !== undefined && aliasGroups[r.id] !== undefined) {
      const chipBg = el('rect', { class: 'badge-bg', x: x + 54, y: y + 8, width: 76, height: 14, fill: groupColor(aliasGroups[r.id]) }, g);
      addPart(node, chipBg, 54, 8, false);
      const chip = el('text', { class: 'badge', x: x + 58, y: y + 19, fill: '#fff' }, g);
      chip.textContent = `heap${alias.heap}@${alias.offset}`;
      addPart(node, chip, 58, 19, true);
    }
    if (r.imported) {
      const imp = el('text', { class: 'badge', x: x + 54, y: y + 19, fill: '#aaa' }, g);
      imp.textContent = 'IMPORTED';
      addPart(node, imp, 54, 19, true);
    }

    const title = el('text', { class: 'title', x: x + 14, y: y + 38 }, g);
    title.textContent = r.name + ' [' + r.id + ']';
    addPart(node, title, 14, 38, true);

    const subText = lt ? `${lt.firstUsePass} 〜 ${lt.lastUsePass}` : '';
    if (subText) {
      const sub = el('text', { class: 'sub', x: x + RES_W - 58, y: y + 19 }, g);
      sub.textContent = subText;
      addPart(node, sub, RES_W - 58, 19, true);
    }

    makeInteractive(g, node, () => select(r.id, resDetail(r)));
  });
}

// レーンラベル(背景)
{
  const width = colX(GRAPH.passes.length) + 200;
  el('text', { x: 8, y: LANE_G - 10, class: 'lane-label' }, laneLayer).textContent = 'GRAPHICS QUEUE';
  el('line', { x1: 0, y1: LANE_G - 24, x2: width, y2: LANE_G - 24, class: 'lane-line' }, laneLayer);
  el('text', { x: 8, y: LANE_C - 10, class: 'lane-label' }, laneLayer).textContent = 'COMPUTE QUEUE';
  el('line', { x1: 0, y1: LANE_C - 24, x2: width, y2: LANE_C - 24, class: 'lane-line' }, laneLayer);
  el('text', { x: 8, y: RES_Y0 - 14, class: 'lane-label' }, laneLayer).textContent = 'RESOURCES';
  el('line', { x1: 0, y1: RES_Y0 - 28, x2: width, y2: RES_Y0 - 28, class: 'lane-line' }, laneLayer);
}

// エッジ(ResourceGraph: write = パス→リソース, read = リソース→パス) + キュー同期
const edges = [];
(GRAPH.edges || []).forEach(e => {
  const isWrite = e.kind === 'write';
  const fromId = e.from, toId = e.to;
  if (!nodes[fromId] || !nodes[toId]) return;
  const path = el('path', { class: isWrite ? 'edge-write' : 'edge-read', 'marker-end': `url(#${isWrite ? 'arrW' : 'arrR'})` }, edgeLayer);
  const label = el('text', { class: 'edge-label' }, edgeLayer);
  label.textContent = e.access + ' v' + e.version;
  edges.push({ fromId, toId, path, label });
});

const batches = (GRAPH.queueSyncs && GRAPH.queueSyncs.batches) || [];
{
  const batchById = {}; batches.forEach(b => batchById[b.id] = b);
  batches.forEach(b => (b.waitsOn || []).forEach(w => {
    const src = batchById[w];
    if (!src || !src.passes.length || !b.passes.length) return;
    const fromId = src.passes[src.passes.length - 1];
    const toId = b.passes[0];
    if (!nodes[fromId] || !nodes[toId]) return;
    const path = el('path', { class: 'edge-sync', 'marker-end': 'url(#arrS)' }, edgeLayer);
    edges.push({ fromId, toId, path, label: null, sideOnly: true });
  }));
}

// エッジの再ルーティング(ノード位置から毎回計算する)
function anchor(node, other) {
  const cx = node.x + node.w / 2, cy = node.y + node.h / 2;
  const ox = other.x + other.w / 2, oy = other.y + other.h / 2;
  const dx = ox - cx, dy = oy - cy;
  if (!arguments[2] /*sideOnlyでない*/ && Math.abs(dy) >= Math.abs(dx)) {
    return dy > 0 ? { x: cx, y: node.y + node.h, vx: 0, vy: 1 } : { x: cx, y: node.y, vx: 0, vy: -1 };
  }
  return dx > 0 ? { x: node.x + node.w, y: cy, vx: 1, vy: 0 } : { x: node.x, y: cy, vx: -1, vy: 0 };
}
function updateEdges() {
  for (const edge of edges) {
    const a = nodes[edge.fromId], b = nodes[edge.toId];
    const p0 = anchor(a, b, edge.sideOnly), p1 = anchor(b, a, edge.sideOnly);
    const k = 55;
    const d = `M${p0.x},${p0.y} C${p0.x + p0.vx * k},${p0.y + p0.vy * k} ${p1.x + p1.vx * k},${p1.y + p1.vy * k} ${p1.x},${p1.y}`;
    edge.path.setAttribute('d', d);
    if (edge.label) {
      edge.label.setAttribute('x', (p0.x + p1.x) / 2 + 6);
      edge.label.setAttribute('y', (p0.y + p1.y) / 2 - 4);
    }
  }
}
updateEdges();

// ドラッグ & クリック
// 注意: ノードをappendChildで最前面に移すとPointer Captureが失効するため、
// キャプチャには頼らずwindowレベルでpointermove/pointerupを処理する。
let dragState = null; // { node, onClick, startX, startY, origX, origY, moved }

function makeInteractive(group, node, onClick) {
  group.addEventListener('pointerdown', ev => {
    if (ev.button !== 0) return;
    dragState = {
      node, onClick,
      startX: ev.clientX, startY: ev.clientY,
      origX: node.x, origY: node.y,
      moved: false
    };
    nodeLayer.appendChild(group); // 最前面へ
    ev.preventDefault();
  });
}

window.addEventListener('pointermove', ev => {
  if (!dragState) return;
  const dx = ev.clientX - dragState.startX, dy = ev.clientY - dragState.startY;
  if (Math.abs(dx) + Math.abs(dy) > 3) dragState.moved = true;
  if (dragState.moved) moveNode(dragState.node, dragState.origX + dx, dragState.origY + dy);
});

window.addEventListener('pointerup', () => {
  if (!dragState) return;
  if (!dragState.moved) dragState.onClick();
  dragState = null;
});

svg.setAttribute('width', Math.max(1200, colX(GRAPH.passes.length) + 200));
svg.setAttribute('height', RES_Y0 + Object.keys(nodes).length * RES_ROW_H + 200);

// 詳細パネル
function barrierTags(t) {
  let s = '';
  if (t.discard) s += '<span class="tag discard">discard</span>';
  if (t.split && t.split !== 'none') s += `<span class="tag split">split:${t.split}</span>`;
  return s;
}
function barrierTable(list) {
  let html = '';
  list.forEach(b => {
    html += `<h2>${b.scope}${b.pass ? ' / ' + b.pass : ''}${b.batch ? ' / ' + b.batch : ''}</h2><table><tr><th>resource</th><th>before</th><th>after</th><th></th></tr>`;
    (b.textures || []).forEach(t => {
      const r = resById[t.resource];
      html += `<tr><td>${r ? r.name : t.resource}</td><td>${t.before}</td><td>${t.after}</td><td>${barrierTags(t)}</td></tr>`;
    });
    html += '</table>';
    if (b.global) html += `<div>global: ${b.global.before} → ${b.global.after}</div>`;
  });
  return html || 'なし';
}
function passDetail(p) {
  const myBarriers = (GRAPH.barriers || []).filter(b => b.pass === p.id);
  const edgeList = (GRAPH.edges || []).filter(e => e.from === p.id || e.to === p.id);
  let html = `<b>${p.name}</b> <small>(${p.id})</small><br>type: ${p.type} / queue: ${p.queue} / async: ${p.async} / culled: ${p.culled}<br>batch: ${p.batch || '-'}`;
  const timing = timingByName[p.name];
  if (timing) html += `<br>GPU時間: ${timing.milliseconds.toFixed(4)} ms (${timing.queue})`;
  html += '<h2>アクセス</h2><table><tr><th>resource</th><th>kind</th><th>ver</th><th>access</th></tr>';
  edgeList.forEach(e => {
    const rid = e.kind === 'write' ? e.to : e.from;
    const r = resById[rid];
    html += `<tr><td>${r ? r.name : rid}</td><td>${e.kind}</td><td>${e.version}</td><td>${e.access}</td></tr>`;
  });
  html += '</table><h2>バリア</h2>' + barrierTable(myBarriers);
  return html;
}
function resDetail(r) {
  const lt = lifetimeByRes[r.id];
  const alias = aliasByRes[r.id];
  let html = `<b>${r.name}</b> <small>(${r.id})</small><br>kind: ${r.kind} / imported: ${r.imported}`;
  if (r.kind === 'texture') html += `<br>${r.format} ${r.width}x${r.height}`;
  if (lt) html += `<br>lifetime: ${lt.firstUsePass} 〜 ${lt.lastUsePass} (transient: ${lt.transient})`;
  if (alias) html += `<br>placement: heap${alias.heap} offset=${alias.offset} size=${alias.size}`;
  const related = (GRAPH.barriers || []).filter(b => (b.textures || []).some(t => t.resource === r.id));
  html += '<h2>関連バリア</h2>' + barrierTable(related);
  return html;
}
let selectedEl = null;
function select(id, html) {
  if (selectedEl) selectedEl.classList.remove('selected');
  selectedEl = document.getElementById('node-' + id);
  if (selectedEl) selectedEl.classList.add('selected');
  document.getElementById('detail').innerHTML = html;
}

// サイドパネル
document.getElementById('summary').innerHTML =
  `passes: ${GRAPH.passes.length} / resources: ${GRAPH.resources.length} / edges: ${(GRAPH.edges || []).length} / batches: ${batches.length}`;
document.getElementById('syncs').innerHTML = batches.map(b =>
  `<div>${b.id} (${b.queue}): [${b.passes.join(', ')}]` +
  ((b.waitsOn && b.waitsOn.length) ? ` waits on [${b.waitsOn.join(', ')}]` : '') + '</div>').join('');
document.getElementById('raw').textContent = JSON.stringify(GRAPH, null, 2);
</script>
</body>
</html>
""";
}
