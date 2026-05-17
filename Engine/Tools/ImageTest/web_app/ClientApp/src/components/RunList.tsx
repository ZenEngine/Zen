import { useEffect, useState } from 'react';
import { Link } from 'react-router-dom';
import { api, type TestRunSummary } from '../api/client';
import { StatusBadge } from './StatusBadge';
import styles from './RunList.module.css';

/**
 * トップページ: テストランの一覧を表示する。
 */
export function RunList() {
  const [runs, setRuns] = useState<TestRunSummary[]>([]);
  const [loading, setLoading] = useState(true);
  const [error, setError] = useState<string | null>(null);

  const load = async () => {
    setLoading(true);
    setError(null);
    try {
      const data = await api.listRuns();
      setRuns(data);
    } catch (e) {
      setError(String(e));
    } finally {
      setLoading(false);
    }
  };

  useEffect(() => { void load(); }, []);

  return (
    <div className={styles.page}>
      <header className={styles.header}>
        <h1>🖼 FLIP 画像テスト</h1>
        <p className={styles.subtitle}>レンダリング画像の差分レビューシステム</p>
      </header>
      <main>
        <div className={styles.toolbar}>
          <h2>テストラン一覧</h2>
          <button className={styles.btnSecondary} onClick={load} type="button">
            🔄 更新
          </button>
        </div>

        {loading && <p className={styles.loading}>読み込み中...</p>}
        {error && <div className={styles.errorBox}>{error}</div>}

        {!loading && !error && runs.length === 0 && (
          <div className={styles.emptyState}>テストランがまだありません。</div>
        )}

        {!loading && runs.length > 0 && (
          <div className={styles.tableWrapper}>
            <table className={styles.table}>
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
              <tbody>
                {runs.map((run) => (
                  <tr key={run.run_id}>
                    <td>
                      <Link to={`/results/${run.run_id}`}>{run.run_id}</Link>
                    </td>
                    <td>
                      {run.pr_number ? (
                        <a
                          href={`https://github.com/${run.repo}/pull/${run.pr_number}`}
                          target="_blank"
                          rel="noreferrer"
                        >
                          #{run.pr_number}
                        </a>
                      ) : '-'}
                    </td>
                    <td><code>{run.commit_sha.slice(0, 7)}</code></td>
                    <td>{run.branch || '-'}</td>
                    <td>{run.passed}/{run.total}</td>
                    <td><StatusBadge status={run.status} /></td>
                    <td>{new Date(run.created_at).toLocaleString('ja-JP')}</td>
                  </tr>
                ))}
              </tbody>
            </table>
          </div>
        )}
      </main>
    </div>
  );
}
