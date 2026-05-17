/**
 * app.js
 * FLIP 画像テスト レビュー - クライアントサイドロジック
 */

// ============================================================
// ルーティング
// ============================================================

function getRunIdFromUrl() {
  const m = location.pathname.match(/^\/results\/(.+)$/);
  return m ? m[1] : null;
}

function showPage(id) {
  document.querySelectorAll('.page').forEach((el) => el.classList.add('hidden'));
  document.getElementById(id).classList.remove('hidden');
}

// ============================================================
// ユーティリティ
// ============================================================

function escapeHtml(str) {
  return String(str)
    .replace(/&/g, '&amp;')
    .replace(/</g, '&lt;')
    .replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;');
}

function formatFloat(v) {
  if (v === null || v === undefined) { return 'N/A'; }
  return parseFloat(v).toFixed(4);
}

function statusBadge(status) {
  const map = {
    pending: ['badge-pending', '⏳ Pending'],
    approved: ['badge-approved', '✅ Approved'],
    rejected: ['badge-rejected', '❌ Rejected'],
  };
  const [cls, label] = map[status] || ['badge-pending', status];
  return `<span class="badge ${cls}">${escapeHtml(label)}</span>`;
}

function passedBadge(passed) {
  return passed
    ? '<span class="badge badge-pass">✓ 合格</span>'
    : '<span class="badge badge-fail">✗ 不合格</span>';
}

async function apiGet(path) {
  const resp = await fetch(path);
  if (!resp.ok) { throw new Error(`${resp.status} ${resp.statusText}`); }
  return resp.json();
}

async function apiPost(path, body) {
  const resp = await fetch(path, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(body),
  });
  if (!resp.ok) { throw new Error(`${resp.status} ${resp.statusText}`); }
  return resp.json();
}

// ============================================================
// トップページ: ラン一覧
// ============================================================

async function loadRunList() {
  const container = document.getElementById('runs-container');
  container.innerHTML = '<p class="loading">読み込み中...</p>';
  try {
    const runs = await apiGet('/api/results');
    if (!runs || runs.length === 0) {
      container.innerHTML = '<div class="empty-state">テストランがまだありません。</div>';
      return;
    }
    const rows = runs.map((run) => `
      <tr>
        <td><a href="/results/${escapeHtml(run.run_id)}">${escapeHtml(run.run_id)}</a></td>
        <td>${run.pr_number ? `<a href="https://github.com/${escapeHtml(run.repo)}/pull/${escapeHtml(run.pr_number)}" target="_blank">#${escapeHtml(run.pr_number)}</a>` : '-'}</td>
        <td><span class="sha-mono">${escapeHtml((run.commit_sha || '').slice(0, 7))}</span></td>
        <td>${escapeHtml(run.branch || '-')}</td>
        <td>${run.passed}/${run.total}</td>
        <td>${statusBadge(run.status)}</td>
        <td>${escapeHtml(run.created_at || '')}</td>
      </tr>
    `).join('');
    container.innerHTML = `
      <table class="runs-table">
        <thead>
          <tr>
            <th>Run ID</th>
            <th>PR</th>
            <th>コミット</th>
            <th>ブランチ</th>
            <th>結果</th>
            <th>ステータス</th>
            <th>日時</th>
          </tr>
        </thead>
        <tbody>${rows}</tbody>
      </table>
    `;
  } catch (e) {
    container.innerHTML = `<div class="error-message">読み込みエラー: ${escapeHtml(e.message)}</div>`;
  }
}

// ============================================================
// レビューページ: 特定ランの結果
// ============================================================

let currentRunId = null;
let currentRunData = null;

async function loadRunResults(runId) {
  currentRunId = runId;
  const container = document.getElementById('results-container');
  container.innerHTML = '<p class="loading">読み込み中...</p>';

  try {
    const data = await apiGet(`/api/results/${encodeURIComponent(runId)}`);
    currentRunData = data;
    renderRunMeta(data);
    renderSummaryBar(data);
    renderTestCards(data.results || []);
    updateActionButtons(data);
  } catch (e) {
    container.innerHTML = `<div class="error-message">読み込みエラー: ${escapeHtml(e.message)}</div>`;
  }
}

function renderRunMeta(data) {
  const el = document.getElementById('run-meta');
  const items = [
    ['Run ID', escapeHtml(data.run_id || '')],
    ['PR', data.pr_number ? `<a href="https://github.com/${escapeHtml(data.repo)}/pull/${escapeHtml(data.pr_number)}" target="_blank">#${escapeHtml(data.pr_number)}</a>` : '-'],
    ['コミット', `<span class="sha-mono">${escapeHtml((data.commit_sha || '').slice(0, 7))}</span>`],
    ['ブランチ', escapeHtml(data.branch || '-')],
    ['ステータス', statusBadge(data.status || 'pending')],
  ].map(([label, value]) => `
    <div class="run-meta-item">
      <span>${label}:</span>
      <span class="run-meta-value">${value}</span>
    </div>
  `).join('');
  el.innerHTML = items;
}

function renderSummaryBar(data) {
  const el = document.getElementById('summary-bar');
  const total = data.total || 0;
  const passed = data.passed || 0;
  const failed = data.failed || 0;
  el.innerHTML = `
    <div class="summary-item">
      <span class="badge badge-pass">✓ 合格: ${passed}</span>
    </div>
    <div class="summary-item">
      <span class="badge badge-fail">✗ 不合格: ${failed}</span>
    </div>
    <div class="summary-item">
      <span style="color: var(--color-text-muted)">合計: ${total}</span>
    </div>
  `;
}

function updateActionButtons(data) {
  const btnApprove = document.getElementById('btn-approve');
  const btnReject = document.getElementById('btn-reject');
  const isDone = data.status === 'approved' || data.status === 'rejected';
  btnApprove.disabled = isDone;
  btnReject.disabled = isDone;
}

function renderTestCards(results) {
  const container = document.getElementById('results-container');
  if (!results || results.length === 0) {
    container.innerHTML = '<div class="empty-state">テスト結果がありません。</div>';
    return;
  }

  const cards = results.map((r) => buildTestCard(r)).join('');
  container.innerHTML = `<div class="test-cards">${cards}</div>`;

  // イベントを登録
  container.querySelectorAll('.test-card-header').forEach((header) => {
    header.addEventListener('click', () => {
      const card = header.closest('.test-card');
      card.classList.toggle('collapsed');
      const body = card.querySelector('.test-card-body');
      body.style.display = card.classList.contains('collapsed') ? 'none' : '';
    });
  });

  // スライダー比較の初期化
  container.querySelectorAll('.compare-slider-container').forEach(initSlider);

  // 画像クリックで拡大表示
  container.querySelectorAll('.image-panel-img img').forEach((img) => {
    img.addEventListener('click', () => openImageModal(img.src));
  });
}

function buildTestCard(r) {
  const cardClass = r.passed ? '' : 'card-fail';
  const runId = currentRunId;
  const testName = r.test_name;
  const encodedName = encodeURIComponent(testName);

  const referenceUrl = `/api/results/${encodeURIComponent(runId)}/${encodedName}/image/reference`;
  const testUrl = `/api/results/${encodeURIComponent(runId)}/${encodedName}/image/test`;
  const diffUrl = `/api/results/${encodeURIComponent(runId)}/${encodedName}/image/diff`;

  const imgOrPlaceholder = (url, alt) => `
    <div class="image-panel-img">
      <img src="${url}" alt="${escapeHtml(alt)}"
           onerror="this.style.display='none'; this.nextElementSibling.style.display='flex';" />
      <div class="image-placeholder" style="display:none;">画像なし</div>
    </div>
  `;

  return `
    <div class="test-card ${cardClass}" data-test-name="${escapeHtml(testName)}">
      <div class="test-card-header">
        <div class="test-card-title">
          <span class="collapse-icon">▼</span>
          ${passedBadge(r.passed)}
          <span>${escapeHtml(testName)}</span>
        </div>
        <div class="test-card-stats">
          <div class="stat-item">
            <span class="stat-label">mean:</span>
            <span class="stat-value">${formatFloat(r.mean_error)}</span>
          </div>
          <div class="stat-item">
            <span class="stat-label">max:</span>
            <span class="stat-value">${formatFloat(r.max_error)}</span>
          </div>
          <div class="stat-item">
            <span class="stat-label">p95:</span>
            <span class="stat-value">${formatFloat(r.percentile_p95)}</span>
          </div>
          <div class="stat-item">
            <span class="stat-label">threshold:</span>
            <span class="stat-value">${formatFloat(r.threshold)}</span>
          </div>
        </div>
      </div>
      <div class="test-card-body">
        <div class="image-compare">
          <div class="image-panel">
            <div class="image-panel-label">参照画像 (Reference)</div>
            ${imgOrPlaceholder(referenceUrl, '参照画像')}
          </div>
          <div class="image-panel">
            <div class="image-panel-label">テスト画像 (Test)</div>
            ${imgOrPlaceholder(testUrl, 'テスト画像')}
          </div>
          <div class="image-panel">
            <div class="image-panel-label">FLIP 差分 (Diff)</div>
            ${imgOrPlaceholder(diffUrl, 'FLIP差分画像')}
          </div>
        </div>
        <div class="compare-slider-wrapper">
          <div class="compare-slider-label">スライダー比較 (参照 ← → テスト)</div>
          <div class="compare-slider-container"
               data-ref="${referenceUrl}"
               data-test="${testUrl}">
            <img src="${testUrl}" alt="テスト"
                 onerror="this.closest('.compare-slider-container').style.display='none'" />
            <div class="compare-slider-overlay" style="width:50%">
              <img src="${referenceUrl}" alt="参照"
                   style="width: 100vw; max-width: none;" />
            </div>
            <div class="compare-slider-divider" style="left:50%"></div>
            <div class="compare-slider-handle" style="left:50%">⇔</div>
          </div>
        </div>
      </div>
    </div>
  `;
}

// ============================================================
// スライダー比較
// ============================================================

function initSlider(container) {
  let isDragging = false;

  const getPercent = (clientX) => {
    const rect = container.getBoundingClientRect();
    const x = Math.max(0, Math.min(clientX - rect.left, rect.width));
    return (x / rect.width) * 100;
  };

  const updateSlider = (percent) => {
    const overlay = container.querySelector('.compare-slider-overlay');
    const divider = container.querySelector('.compare-slider-divider');
    const handle = container.querySelector('.compare-slider-handle');
    if (overlay) { overlay.style.width = `${percent}%`; }
    if (divider) { divider.style.left = `${percent}%`; }
    if (handle) { handle.style.left = `${percent}%`; }

    // オーバーレイ内の画像は常に全幅
    const overlayImg = overlay && overlay.querySelector('img');
    if (overlayImg) {
      const bgImg = container.querySelector(':scope > img');
      if (bgImg) {
        overlayImg.style.width = `${bgImg.offsetWidth}px`;
      }
    }
  };

  container.addEventListener('mousedown', (e) => {
    isDragging = true;
    updateSlider(getPercent(e.clientX));
    e.preventDefault();
  });

  window.addEventListener('mousemove', (e) => {
    if (!isDragging) { return; }
    updateSlider(getPercent(e.clientX));
  });

  window.addEventListener('mouseup', () => { isDragging = false; });

  container.addEventListener('touchstart', (e) => {
    isDragging = true;
    updateSlider(getPercent(e.touches[0].clientX));
    e.preventDefault();
  }, { passive: false });

  container.addEventListener('touchmove', (e) => {
    if (!isDragging) { return; }
    updateSlider(getPercent(e.touches[0].clientX));
    e.preventDefault();
  }, { passive: false });

  window.addEventListener('touchend', () => { isDragging = false; });
}

// ============================================================
// 画像モーダル
// ============================================================

function openImageModal(src) {
  const modal = document.getElementById('modal-image');
  const img = document.getElementById('modal-image-src');
  img.src = src;
  modal.classList.remove('hidden');
}

function closeImageModal() {
  document.getElementById('modal-image').classList.add('hidden');
}

// ============================================================
// Approve / Reject
// ============================================================

async function handleApprove() {
  const btn = document.getElementById('btn-approve');
  btn.disabled = true;
  btn.textContent = '処理中...';
  try {
    await apiPost(`/api/results/${encodeURIComponent(currentRunId)}/approve`, {});
    alert('✅ Approveしました。PRのマージが許可されます。');
    await loadRunResults(currentRunId);
  } catch (e) {
    alert(`エラー: ${e.message}`);
    btn.disabled = false;
    btn.textContent = '✅ すべてApprove';
  }
}

function openRejectModal() {
  document.getElementById('modal-reject').classList.remove('hidden');
  document.getElementById('reject-reason').value = '';
  document.getElementById('reject-reason').focus();
}

function closeRejectModal() {
  document.getElementById('modal-reject').classList.add('hidden');
}

async function handleRejectConfirm() {
  const reason = document.getElementById('reject-reason').value.trim() || '画像テストがRejectされました。';
  closeRejectModal();
  const btn = document.getElementById('btn-reject');
  btn.disabled = true;
  btn.textContent = '処理中...';
  try {
    await apiPost(`/api/results/${encodeURIComponent(currentRunId)}/reject`, { reason });
    alert(`❌ Rejectしました。\n\n理由: ${reason}`);
    await loadRunResults(currentRunId);
  } catch (e) {
    alert(`エラー: ${e.message}`);
    btn.disabled = false;
    btn.textContent = '❌ Reject';
  }
}

// ============================================================
// 初期化
// ============================================================

document.addEventListener('DOMContentLoaded', () => {
  const runId = getRunIdFromUrl();

  if (runId) {
    // レビューページ
    showPage('page-review');
    loadRunResults(runId);

    document.getElementById('btn-approve').addEventListener('click', handleApprove);
    document.getElementById('btn-reject').addEventListener('click', openRejectModal);
    document.getElementById('btn-reject-confirm').addEventListener('click', handleRejectConfirm);
    document.getElementById('btn-reject-cancel').addEventListener('click', closeRejectModal);
    document.getElementById('btn-close-image').addEventListener('click', closeImageModal);
    document.getElementById('modal-image-overlay').addEventListener('click', closeImageModal);
    document.querySelector('#modal-reject .modal-overlay').addEventListener('click', closeRejectModal);

    document.addEventListener('keydown', (e) => {
      if (e.key === 'Escape') {
        closeImageModal();
        closeRejectModal();
      }
    });
  } else {
    // トップページ
    showPage('page-list');
    loadRunList();

    document.getElementById('btn-refresh-list').addEventListener('click', loadRunList);
  }
});
