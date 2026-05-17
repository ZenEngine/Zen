import { useEffect, useMemo, useState } from 'react';
import { Link } from 'react-router-dom';
import { api, type TestRunSummary } from '../api/client';
import styles from './RunList.module.css';

type PrSummary = {
  key: string;
  repo: string;
  prNumber: string;
  latestRunId: string;
  latestStatus: TestRunSummary['status'];
  latestPassed: number;
  latestTotal: number;
  runCount: number;
  lastUpdated: string;
};

function toPrKey(repo: string, prNumber: string): string {
  return encodeURIComponent(`${repo}::${prNumber}`);
}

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

  const prSummaries = useMemo<PrSummary[]>(() => {
    const grouped = new Map<string, TestRunSummary[]>();
    for (const run of runs) {
      if (!run.repo || !run.pr_number) {
        continue;
      }

      const key = `${run.repo}::${run.pr_number}`;
      const list = grouped.get(key) ?? [];
      list.push(run);
      grouped.set(key, list);
    }

    return Array.from(grouped.entries())
      .map(([key, prRuns]) => {
        const latest = [...prRuns].sort((a, b) =>
          new Date(b.created_at).getTime() - new Date(a.created_at).getTime())[0];

        return {
          key,
          repo: latest.repo,
          prNumber: latest.pr_number,
          latestRunId: latest.run_id,
          latestStatus: latest.status,
          latestPassed: latest.passed,
          latestTotal: latest.total,
          runCount: prRuns.length,
          lastUpdated: latest.created_at,
        };
      })
      .sort((a, b) => new Date(b.lastUpdated).getTime() - new Date(a.lastUpdated).getTime());
  }, [runs]);

  return (
    <div className={styles.page}>
      <header className={styles.header}>
        <h1>🖼 FLIP 画像テスト</h1>
        <p className={styles.subtitle}>PRごとのサマリーから結果ページへ遷移できます</p>
      </header>

      <main>
        <div className={styles.toolbar}>
          <h2>PRサマリー</h2>
          <button className={styles.btnSecondary} onClick={load} type="button">
            🔄 更新
          </button>
        </div>

        {loading && <p className={styles.loading}>読み込み中...</p>}
        {error && <div className={styles.errorBox}>{error}</div>}

        {!loading && !error && prSummaries.length === 0 && (
          <div className={styles.emptyState}>PRサマリーがまだありません。</div>
        )}

        {!loading && prSummaries.length > 0 && (
          <div className={styles.summaryGrid}>
            {prSummaries.map((summary) => (
              <article key={summary.key} className={styles.summaryCard}>
                <div className={styles.summaryHeader}>
                  <a href={`https://github.com/${summary.repo}/pull/${summary.prNumber}`} target="_blank" rel="noreferrer">
                    {summary.repo} #{summary.prNumber}
                  </a>
                  <span className={styles.status}>{summary.latestStatus}</span>
                </div>
                <div className={styles.summaryBody}>
                  <p>最新結果: {summary.latestPassed}/{summary.latestTotal}</p>
                  <p>Run数: {summary.runCount}</p>
                  <p>最終更新: {new Date(summary.lastUpdated).toLocaleString('ja-JP')}</p>
                </div>
                <div className={styles.summaryLinks}>
                  <Link to={`/prs/${toPrKey(summary.repo, summary.prNumber)}`}>PR結果ページへ</Link>
                  <Link to={`/results/${summary.latestRunId}`}>最新Run詳細へ</Link>
                </div>
              </article>
            ))}
          </div>
        )}
      </main>
    </div>
  );
}
