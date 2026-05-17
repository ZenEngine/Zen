import { useCallback, useEffect, useState } from 'react';
import { Link, useParams } from 'react-router-dom';
import { api, type TestRunDetail } from '../api/client';
import { StatusBadge } from './StatusBadge';
import { TestCard } from './TestCard';
import { useTestRunHub } from '../hooks/useTestRunHub';
import styles from './RunReview.module.css';

/**
 * レビューページ: 特定のテストランの差分を確認し Approve/Reject する。
 */
export function RunReview() {
  const { runId } = useParams<{ runId: string }>();
  const [run, setRun] = useState<TestRunDetail | null>(null);
  const [loading, setLoading] = useState(true);
  const [error, setError] = useState<string | null>(null);
  const [actionInProgress, setActionInProgress] = useState(false);
  const [showRejectModal, setShowRejectModal] = useState(false);
  const [rejectReason, setRejectReason] = useState('');

  const load = useCallback(async () => {
    if (!runId) { return; }
    try {
      const data = await api.getRun(runId);
      setRun(data);
      setError(null);
    } catch (e) {
      setError(String(e));
    } finally {
      setLoading(false);
    }
  }, [runId]);

  useEffect(() => { void load(); }, [load]);

  // SignalR によるリアルタイム更新
  useTestRunHub(
    runId,
    () => void load(),
    () => void load(),
  );

  const handleApprove = async () => {
    if (!runId) { return; }
    setActionInProgress(true);
    try {
      await api.approve(runId);
      await load();
      alert('✅ Approveしました。PRのマージが許可されます。');
    } catch (e) {
      alert(`エラー: ${String(e)}`);
    } finally {
      setActionInProgress(false);
    }
  };

  const handleRejectConfirm = async () => {
    if (!runId) { return; }
    setShowRejectModal(false);
    setActionInProgress(true);
    try {
      await api.reject(runId, rejectReason || '画像テストがRejectされました。');
      await load();
      alert(`❌ Rejectしました。`);
    } catch (e) {
      alert(`エラー: ${String(e)}`);
    } finally {
      setActionInProgress(false);
      setRejectReason('');
    }
  };

  const isDone = run?.status === 'approved' || run?.status === 'rejected';

  return (
    <div className={styles.page}>
      <header className={styles.header}>
        <div className={styles.nav}>
          <Link to="/" className={styles.btnLink}>← 一覧に戻る</Link>
        </div>
        <h1>🖼 FLIP 画像テスト レビュー</h1>
        {run && <RunMeta run={run} />}
      </header>

      <main>
        {loading && <p className={styles.loading}>読み込み中...</p>}
        {error && <div className={styles.errorBox}>{error}</div>}

        {run && (
          <>
            {/* ツールバー */}
            <div className={styles.toolbar}>
              <div className={styles.summaryBar}>
                <StatusBadge status="pass" />&nbsp;{run.passed}
                &nbsp;&nbsp;
                <StatusBadge status="fail" />&nbsp;{run.failed}
                &nbsp;&nbsp;
                <span className={styles.total}>合計: {run.total}</span>
              </div>
              <div className={styles.actions}>
                <button
                  className={styles.btnApprove}
                  disabled={isDone || actionInProgress}
                  onClick={() => void handleApprove()}
                  type="button"
                >
                  ✅ すべてApprove
                </button>
                <button
                  className={styles.btnReject}
                  disabled={isDone || actionInProgress}
                  onClick={() => setShowRejectModal(true)}
                  type="button"
                >
                  ❌ Reject
                </button>
              </div>
            </div>

            {/* テスト結果カード */}
            <div className={styles.cards}>
              {run.results.map((r) => (
                <TestCard key={r.test_name} runId={run.run_id} result={r} />
              ))}
              {run.results.length === 0 && (
                <div className={styles.emptyState}>テスト結果がありません。</div>
              )}
            </div>
          </>
        )}
      </main>

      {/* Reject モーダル */}
      {showRejectModal && (
        <div className={styles.modal} onClick={() => setShowRejectModal(false)}>
          <div className={styles.modalOverlay} />
          <div className={styles.modalContent} onClick={(e) => e.stopPropagation()}>
            <h3>Rejectの理由を入力してください</h3>
            <textarea
              value={rejectReason}
              onChange={(e) => setRejectReason(e.target.value)}
              placeholder="Rejectの理由（PRにコメントとして投稿されます）"
              rows={4}
              className={styles.textarea}
            />
            <div className={styles.modalActions}>
              <button
                className={styles.btnReject}
                onClick={() => void handleRejectConfirm()}
                type="button"
              >
                Rejectする
              </button>
              <button
                className={styles.btnSecondary}
                onClick={() => setShowRejectModal(false)}
                type="button"
              >
                キャンセル
              </button>
            </div>
          </div>
        </div>
      )}
    </div>
  );
}

// ----------------------------------------------------------------
// RunMeta
// ----------------------------------------------------------------

function RunMeta({ run }: { run: TestRunDetail }) {
  return (
    <div className={styles.meta}>
      <MetaItem label="Run ID" value={run.run_id} mono />
      <MetaItem
        label="PR"
        value={
          run.pr_number
            ? <a href={`https://github.com/${run.repo}/pull/${run.pr_number}`} target="_blank" rel="noreferrer">#{run.pr_number}</a>
            : '-'
        }
      />
      <MetaItem label="コミット" value={run.commit_sha.slice(0, 7)} mono />
      <MetaItem label="ブランチ" value={run.branch || '-'} />
      <MetaItem label="ステータス" value={<StatusBadge status={run.status} />} />
    </div>
  );
}

function MetaItem({ label, value, mono }: { label: string; value: React.ReactNode; mono?: boolean }) {
  return (
    <div className={styles.metaItem}>
      <span className={styles.metaLabel}>{label}:</span>
      <span className={mono ? styles.metaMono : styles.metaValue}>{value}</span>
    </div>
  );
}
