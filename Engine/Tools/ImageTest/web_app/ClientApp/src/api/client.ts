// API通信用クライアント

export interface TestRunSummary {
  run_id: string;
  pr_number: string;
  commit_sha: string;
  branch: string;
  repo: string;
  total: number;
  passed: number;
  failed: number;
  all_passed: boolean;
  status: 'pending' | 'approved' | 'rejected';
  created_at: string;
}

export interface TestResultItem {
  test_name: string;
  mean_error: number;
  max_error: number;
  percentile_p95: number;
  threshold: number;
  passed: boolean;
  width: number;
  height: number;
}

export interface TestRunDetail extends TestRunSummary {
  results: TestResultItem[];
}

export interface ImageUrls {
  reference: string | null;
  test: string | null;
  diff: string | null;
}

async function request<T>(path: string, options?: RequestInit): Promise<T> {
  const resp = await fetch(path, options);
  if (!resp.ok) {
    const text = await resp.text();
    throw new Error(`${resp.status} ${resp.statusText}: ${text}`);
  }
  return resp.json() as Promise<T>;
}

export const api = {
  /** 全ランの一覧を取得 */
  listRuns: (): Promise<TestRunSummary[]> =>
    request('/api/results'),

  /** 特定ランの詳細を取得 */
  getRun: (runId: string): Promise<TestRunDetail> =>
    request(`/api/results/${encodeURIComponent(runId)}`),

  /** テストの画像URLを取得 */
  getImageUrls: (runId: string, testName: string): Promise<ImageUrls> =>
    request(`/api/results/${encodeURIComponent(runId)}/images?testName=${encodeURIComponent(testName)}`),

  /** Approve */
  approve: (runId: string): Promise<{ status: string }> =>
    request(`/api/results/${encodeURIComponent(runId)}/approve`, { method: 'POST' }),

  /** Reject */
  reject: (runId: string, reason: string): Promise<{ status: string }> =>
    request(`/api/results/${encodeURIComponent(runId)}/reject`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ reason }),
    }),
};
