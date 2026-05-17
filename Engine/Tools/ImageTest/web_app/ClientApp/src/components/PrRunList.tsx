import { useEffect, useMemo, useState } from 'react';
import { Link, useParams } from 'react-router-dom';
import { api, type TestRunSummary } from '../api/client';
import styles from './PrRunList.module.css';

export function PrRunList() {
  const { prKey } = useParams<{ prKey: string }>();
  const [runs, setRuns] = useState<TestRunSummary[]>([]);
  const [loading, setLoading] = useState(true);
  const [error, setError] = useState<string | null>(null);

  const { repo, prNumber } = useMemo(() => {
    const decoded = decodeURIComponent(prKey ?? '');
    const separatorIndex = decoded.lastIndexOf('::');
    if (separatorIndex < 0) {
      return { repo: '', prNumber: '' };
    }

    return {
      repo: decoded.slice(0, separatorIndex),
      prNumber: decoded.slice(separatorIndex + 2),
    };
  }, [prKey]);

  useEffect(() => {
    const load = async () => {
      setLoading(true);
      setError(null);
      try {
        const allRuns = await api.listRuns();
        const filteredRuns = allRuns.filter((run) => run.repo === repo && run.pr_number === prNumber);
        setRuns(filteredRuns);
      } catch (e) {
        setError(String(e));
      } finally {
        setLoading(false);
      }
    };

    if (repo && prNumber) {
      void load();
    } else {
      setLoading(false);
      setError('PRキーが不正です。');
    }
  }, [repo, prNumber]);

  return (
    <div className={styles.page}>
      <header className={styles.header}>
        <div className={styles.nav}>
          <Link to="/" className={styles.btnLink}>← サマリーに戻る</Link>
        </div>
        <h1>PR別 画像テスト結果</h1>
        <p className={styles.subtitle}>
          {repo ? (
            <a href={`https://github.com/${repo}/pull/${prNumber}`} target="_blank" rel="noreferrer">
              {repo} #{prNumber}
            </a>
          ) : '-'}
        </p>
      </header>

      {loading && <p className={styles.loading}>読み込み中...</p>}
      {error && <div className={styles.errorBox}>{error}</div>}

      {!loading && !error && runs.length === 0 && (
        <div className={styles.emptyState}>このPRのテストランはまだありません。</div>
      )}

      {!loading && runs.length > 0 && (
        <div className={styles.tableWrapper}>
          <table className={styles.table}>
            <thead>
              <tr>
                <th>Run ID</th>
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
                  <td><code>{run.commit_sha.slice(0, 7)}</code></td>
                  <td>{run.branch || '-'}</td>
                  <td>{run.passed}/{run.total}</td>
                  <td>{run.status}</td>
                  <td>{new Date(run.created_at).toLocaleString('ja-JP')}</td>
                </tr>
              ))}
            </tbody>
          </table>
        </div>
      )}
    </div>
  );
}
