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
  body { margin:0; font-family:'Segoe UI', sans-serif; background:#1e1e1e; color:#ddd; display:flex; flex-direction:column; height:100vh; }
  #tabbar { display:flex; align-items:center; gap:2px; padding:0 12px; background:#252526; border-bottom:1px solid #444; flex:0 0 auto; }
  .tabbtn { font:inherit; font-size:12.5px; color:#bbb; background:none; border:none; border-bottom:2px solid transparent; padding:11px 18px; cursor:pointer; }
  .tabbtn:hover { color:#fff; }
  .tabbtn.active { color:#4fc1ff; border-bottom-color:#4fc1ff; }
  .statbar { margin-left:auto; display:flex; gap:16px; font-size:11px; color:#8f8f8f; font-variant-numeric:tabular-nums; }
  .statbar b { color:#e0e0e0; font-weight:600; }
  .statbar .hero { color:#4fc1ff; font-weight:600; }
  #content { flex:1 1 auto; position:relative; overflow:hidden; }
  .tab { display:none; position:absolute; inset:0; }
  .tab.active { display:block; }
  .scroll { height:100%; overflow:auto; padding:18px 22px 48px; }
  .top { display:flex; height:100%; overflow:hidden; }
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

  /* ===== タブ内: メモリ/寿命パネル ===== */
  .panel { margin-bottom:22px; }
  .panel > h3 { font-size:12px; color:#9cdcfe; margin:0 0 8px; border-bottom:1px solid #444; padding-bottom:5px; display:flex; justify-content:space-between; align-items:baseline; font-weight:600; }
  .panel > h3 span { color:#777; font-weight:400; font-size:11px; }
  .pbody { overflow-x:auto; }
  .gantt { min-width:700px; font-size:11px; }
  .grow { display:grid; grid-template-columns:210px 1fr; align-items:center; height:20px; }
  .grow:hover { background:rgba(255,255,255,.035); }
  .glabel { white-space:nowrap; overflow:hidden; text-overflow:ellipsis; padding-right:10px; color:#cfcfcf; }
  .glabel .dot { display:inline-block; width:8px; height:8px; border-radius:2px; margin-right:7px; vertical-align:middle; }
  .gtrack { position:relative; height:20px; border-left:1px solid #444; }
  .bar { position:absolute; top:4px; height:12px; border-radius:2px; box-shadow:inset 0 0 0 1px rgba(255,255,255,.2); }
  .bar.imp { background-image:repeating-linear-gradient(45deg, transparent, transparent 3px, rgba(0,0,0,.4) 3px, rgba(0,0,0,.4) 6px); }
  .heap { margin-bottom:16px; }
  .heap h4 { font-size:11px; color:#aaa; margin:0 0 6px; display:flex; justify-content:space-between; font-weight:600; }
  .heap h4 b { color:#e0e0e0; }
  .heap canvas { width:100%; display:block; border:1px solid #444; border-radius:6px; background:#161616; }
  #tt { position:fixed; z-index:50; pointer-events:none; background:#2d2d30; color:#eee; border:1px solid #555; border-radius:6px; padding:6px 9px; font-size:11px; box-shadow:0 6px 20px rgba(0,0,0,.55); opacity:0; transition:opacity .08s; max-width:280px; white-space:pre-line; }
</style>
</head>
<body>
<div id="tabbar">
  <button class="tabbtn active" data-tab="graph">依存グラフ</button>
  <button class="tabbtn" data-tab="life">リソース寿命</button>
  <button class="tabbtn" data-tab="heap">ヒープ・エイリアシング</button>
  <div class="statbar" id="stats"></div>
</div>
<div id="content">
<div class="tab active" id="tab-graph">
<div class="top">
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
</div><!-- .top -->
</div><!-- #tab-graph -->
<div class="tab" id="tab-life">
  <div class="scroll"><div class="panel"><h3>リソース寿命 (lifetimes)<span>バー = first→last access · 縞 = imported · 色 = 同一メモリ群</span></h3><div class="pbody"><div class="gantt" id="gantt"></div></div></div></div>
</div>
<div class="tab" id="tab-heap">
  <div class="scroll"><div class="panel"><h3>ヒープ・エイリアシング (aliases)<span>x = pass タイムライン · y = heap bytes · 同色の矩形 = 同じメモリを時分割で再利用</span></h3><div class="pbody" id="heaps"></div></div></div>
</div>
</div><!-- #content -->
<div id="tt"></div>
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

// ===== 下段パネル: 統計 + 寿命Gantt + ヒープ・エイリアシング(既存の GRAPH/passIndex/resById/aliasGroups/groupColor を再利用)=====
(function(){
  const N = GRAPH.passes.length || 1;
  const px = id => passIndex[id];
  // 色はエイリアスグループ(同一メモリ群)で統一。非エイリアスは id から安定 hue、imported は灰。
  function resColor(id){
    if (aliasGroups[id] !== undefined) return groupColor(aliasGroups[id]);
    const r = resById[id]; if (r && r.imported) return '#8a8a8a';
    let h = 0; for (let i = 0; i < id.length; ++i) h = (h * 31 + id.charCodeAt(i)) % 360;
    return 'hsl(' + h + ' 40% 44%)';
  }
  function fmtBytes(b){ if(b==null) return '-'; if(b<1024) return b+' B'; const u=['KB','MB','GB']; let i=-1,v=b; do{v/=1024;i++;}while(v>=1024&&i<u.length-1); return v.toFixed(v>=100?0:v>=10?1:2)+' '+u[i]; }
  const tt = document.getElementById('tt');
  function showTT(e,t){ tt.textContent=t; tt.style.opacity=1; let x=e.clientX+14,y=e.clientY+14; if(x+tt.offsetWidth>innerWidth)x=e.clientX-tt.offsetWidth-14; if(y+tt.offsetHeight>innerHeight)y=e.clientY-tt.offsetHeight-14; tt.style.left=x+'px'; tt.style.top=y+'px'; }
  function hideTT(){ tt.style.opacity=0; }

  const lifetimes = GRAPH.lifetimes || [], aliases = GRAPH.aliases || [];
  // ---- stats ----
  const active = GRAPH.passes.filter(p=>!p.culled).length, culled = GRAPH.passes.length-active;
  const transient = lifetimes.filter(l=>l.transient).length;
  const heapPeak={}; let placed=0; aliases.forEach(a=>{ heapPeak[a.heap]=Math.max(heapPeak[a.heap]||0,a.offset+a.size); placed+=a.size; });
  const physical = Object.values(heapPeak).reduce((s,v)=>s+v,0);
  const saved = placed>0 ? Math.max(0,1-physical/placed) : 0;
  document.getElementById('stats').innerHTML =
    '<span><b>'+active+'</b> passes'+(culled?' <span style="color:#666">+'+culled+' culled</span>':'')+'</span>'
    +'<span><b>'+transient+'</b> transient</span>'
    +'<span><b>'+Object.keys(heapPeak).length+'</b> heaps</span>'
    +'<span><b>'+fmtBytes(physical)+'</b> resident</span>'
    +'<span class="hero"><b>'+(saved*100).toFixed(0)+'%</b> saved by aliasing</span>';

  // ---- lifetimes Gantt ----
  const rows = lifetimes.filter(l=>px(l.firstUsePass)!=null).slice()
    .sort((a,b)=>(px(a.firstUsePass)-px(b.firstUsePass))||(px(a.lastUsePass)-px(b.lastUsePass)));
  let gh='';
  for(const l of rows){
    const r=resById[l.resource]||{name:l.resource}, f=px(l.firstUsePass), t=px(l.lastUsePass);
    const left=f/N*100, w=(t-f+1)/N*100, c=resColor(l.resource);
    gh+='<div class="grow"><div class="glabel" title="'+r.name+'"><span class="dot" style="background:'+c+'"></span>'+r.name+'</div>'
      +'<div class="gtrack"><div class="bar'+(l.transient?'':' imp')+'" style="left:'+left+'%;width:'+w+'%;background:'+c+'" '
      +'data-tt="'+r.name+' ['+l.resource+']\n'+(l.transient?'transient':'imported')+'\n'+GRAPH.passes[f].name+' → '+GRAPH.passes[t].name+' ('+(t-f+1)+' pass)"></div></div></div>';
  }
  const gEl=document.getElementById('gantt'); gEl.innerHTML=gh;
  gEl.querySelectorAll('.bar').forEach(b=>{ b.onmousemove=e=>showTT(e,b.dataset.tt); b.onmouseleave=hideTT; });

  // ---- heap aliasing map ----
  const byHeap={}; aliases.forEach(a=>{ (byHeap[a.heap]=byHeap[a.heap]||[]).push(a); });
  const heapsEl=document.getElementById('heaps'); const canvases=[];
  if(!Object.keys(byHeap).length){ heapsEl.innerHTML='<div style="color:#777;font-size:11px">このダンプにエイリアス配置はありません</div>'; }
  Object.keys(byHeap).sort((a,b)=>a-b).forEach(h=>{
    const items=byHeap[h], cap=items.reduce((m,a)=>Math.max(m,a.offset+a.size),0);
    const d=document.createElement('div'); d.className='heap';
    d.innerHTML='<h4><b>heap '+h+'</b><span>'+fmtBytes(cap)+' resident · '+items.length+' placements</span></h4><canvas></canvas>';
    heapsEl.appendChild(d); canvases.push([d.querySelector('canvas'), items, cap]);
  });
  function rr(ctx,x,y,w,h,r){ r=Math.min(r,w/2,h/2); ctx.beginPath(); ctx.moveTo(x+r,y); ctx.arcTo(x+w,y,x+w,y+h,r); ctx.arcTo(x+w,y+h,x,y+h,r); ctx.arcTo(x,y+h,x,y,r); ctx.arcTo(x,y,x+w,y,r); ctx.closePath(); }
  function drawHeaps(){
    for(const [cv,items,cap] of canvases){
      const dpr=Math.min(devicePixelRatio||1,2), W=cv.clientWidth||900, H=240;
      cv.width=W*dpr; cv.height=H*dpr; cv.style.height=H+'px';
      const ctx=cv.getContext('2d'); ctx.setTransform(dpr,0,0,dpr,0,0); ctx.clearRect(0,0,W,H);
      const pL=58,pR=8,pT=8,pB=18, gw=W-pL-pR, ghh=H-pT-pB;
      const X=i=>pL+(i/N)*gw, Y=b=>pT+(cap?b/cap:0)*ghh;
      ctx.strokeStyle='rgba(255,255,255,.08)'; ctx.fillStyle='#888'; ctx.font='10px ui-monospace,Consolas,monospace'; ctx.textBaseline='middle';
      for(let k=0;k<=4;k++){ const b=cap*k/4, yy=Y(b); ctx.beginPath(); ctx.moveTo(pL,yy); ctx.lineTo(W-pR,yy); ctx.stroke(); ctx.textAlign='right'; ctx.fillText(fmtBytes(b),pL-6,yy); }
      cv._hits=[];
      for(const a of items){
        const l=lifetimeByRes[a.resource]; if(!l) continue;
        const f=px(l.firstUsePass), t=px(l.lastUsePass); if(f==null||t==null) continue;
        const rx=X(f), rw=X(t+1)-X(f), ry=Y(a.offset), rh=(cap?a.size/cap:0)*ghh, c=resColor(a.resource);
        ctx.fillStyle=c; ctx.globalAlpha=.85; rr(ctx,rx+1,ry+1,Math.max(rw-2,2),Math.max(rh-2,1),2); ctx.fill(); ctx.globalAlpha=1;
        const nm=(resById[a.resource]||{}).name||a.resource;
        if(rh>12&&rw>46){ ctx.fillStyle='#fff'; ctx.shadowColor='rgba(0,0,0,.8)'; ctx.shadowBlur=2; ctx.textAlign='left'; ctx.fillText(nm,rx+6,ry+rh/2); ctx.shadowBlur=0; }
        cv._hits.push({x:rx+1,y:ry+1,w:Math.max(rw-2,2),h:Math.max(rh-2,1),tt:nm+'\noffset '+fmtBytes(a.offset)+' · '+fmtBytes(a.size)+'\n'+(GRAPH.passes[f]||{}).name+' → '+(GRAPH.passes[t]||{}).name});
      }
      cv.onmousemove=e=>{ const rc=cv.getBoundingClientRect(), mx=e.clientX-rc.left, my=e.clientY-rc.top; const hit=(cv._hits||[]).find(h=>mx>=h.x&&mx<=h.x+h.w&&my>=h.y&&my<=h.y+h.h); if(hit)showTT(e,hit.tt); else hideTT(); };
      cv.onmouseleave=hideTT;
    }
  }
  // タブ切替。canvas は非表示だと幅0になるので、ヒープタブを開いた時に描画する。
  document.querySelectorAll('.tabbtn').forEach(btn=>{
    btn.onclick=()=>{
      const t=btn.dataset.tab;
      document.querySelectorAll('.tabbtn').forEach(b=>b.classList.toggle('active', b===btn));
      document.querySelectorAll('.tab').forEach(p=>p.classList.toggle('active', p.id==='tab-'+t));
      if(t==='heap') drawHeaps();
    };
  });
  let rt; addEventListener('resize',()=>{ clearTimeout(rt); rt=setTimeout(()=>{ if(document.getElementById('tab-heap').classList.contains('active')) drawHeaps(); },120); });
})();
</script>
</body>
</html>
""";
}
