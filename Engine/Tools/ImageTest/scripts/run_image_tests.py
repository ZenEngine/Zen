#!/usr/bin/env python3
"""
run_image_tests.py
CIから呼び出す画像テスト実行スクリプト。
flip_compareツールを使って参照画像とテスト画像を比較し、
結果をWebサーバーにアップロードする。
"""

import argparse
import json
import os
import subprocess
import sys
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path


def find_flip_compare(build_dir: Path) -> Path:
    """flip_compare実行ファイルのパスを解決する。"""
    candidates = [
        build_dir / "flip_compare" / "flip_compare",
        build_dir / "flip_compare" / "flip_compare.exe",
        build_dir / "flip_compare",
        build_dir / "flip_compare.exe",
        build_dir / "Release" / "flip_compare.exe",
        build_dir / "Debug" / "flip_compare.exe",
    ]
    for candidate in candidates:
        if candidate.exists():
            return candidate
    raise FileNotFoundError(f"flip_compareが見つかりません。ビルドディレクトリ: {build_dir}")


def run_single_test(
    flip_compare_path: Path,
    reference_path: Path,
    test_path: Path,
    output_dir: Path,
    test_name: str,
    threshold: float,
) -> dict:
    """1つのテストケースを実行してJSONを返す。"""
    output_dir.mkdir(parents=True, exist_ok=True)

    cmd = [
        str(flip_compare_path),
        "--reference", str(reference_path),
        "--test", str(test_path),
        "--output", str(output_dir),
        "--name", test_name,
        "--threshold", str(threshold),
    ]

    print(f"  実行: {' '.join(cmd)}")
    result = subprocess.run(cmd, capture_output=True, text=True)
    print(result.stdout)
    if result.stderr:
        print(result.stderr, file=sys.stderr)

    # 結果JSONを読み込む
    json_path = output_dir / f"{test_name}_result.json"
    if json_path.exists():
        with open(json_path, encoding="utf-8") as f:
            return json.load(f)
    else:
        return {
            "test_name": test_name,
            "mean_error": 1.0,
            "max_error": 1.0,
            "percentile_p95": 1.0,
            "threshold": threshold,
            "passed": False,
            "reference_image": str(reference_path),
            "test_image": str(test_path),
            "diff_image": "",
            "error": f"flip_compareが失敗しました (終了コード: {result.returncode})",
        }


def collect_test_pairs(reference_dir: Path, test_dir: Path) -> list[tuple[str, Path, Path]]:
    """
    参照ディレクトリとテストディレクトリからテストペアを収集する。
    """
    pairs = []
    for ref_file in sorted(reference_dir.rglob("*.png")):
        relative = ref_file.relative_to(reference_dir)
        test_file = test_dir / relative
        if test_file.exists():
            test_name = str(relative.with_suffix("")).replace(os.sep, "/")
            pairs.append((test_name, ref_file, test_file))
        else:
            print(f"  警告: テスト画像が見つかりません: {test_file}", file=sys.stderr)
    return pairs


def _upload_image(server_url: str, run_id: str, test_name: str, kind: str, image_path: str) -> None:
    """単一画像をASP.NET Core サーバーにアップロードする。"""
    if not Path(image_path).exists():
        return
    with open(image_path, "rb") as f:
        image_data = f.read()
    params = urllib.parse.urlencode({"testName": test_name, "kind": kind})
    encoded_run_id = urllib.parse.quote(run_id, safe="")
    url = f"{server_url}/api/results/{encoded_run_id}/image?{params}"
    req = urllib.request.Request(url, data=image_data, headers={"Content-Type": "image/png"}, method="POST")
    try:
        with urllib.request.urlopen(req, timeout=30):
            pass
    except urllib.error.URLError as e:
        print(f"  警告: 画像アップロードに失敗しました ({test_name}/{kind}): {e}", file=sys.stderr)


def upload_results(server_url: str, summary: dict, output_dir: Path) -> None:
    """結果をWebサーバーにアップロードする。"""
    try:
        # サマリー JSON のフィールド名を ASP.NET Core の DTO に合わせて変換 (camelCase)
        def snake_to_pascal(d: dict) -> dict:
            key_map = {
                "run_id": "runId",
                "pr_number": "prNumber",
                "commit_sha": "commitSha",
                "vcs_provider": "vcsProvider",
                "all_passed": "allPassed",
                "test_name": "testName",
                "mean_error": "meanError",
                "max_error": "maxError",
                "percentile_p95": "percentileP95",
            }
            out: dict = {}
            for k, v in d.items():
                new_key = key_map.get(k, k)
                if isinstance(v, list):
                    out[new_key] = [snake_to_pascal(i) if isinstance(i, dict) else i for i in v]
                else:
                    out[new_key] = v
            return out

        payload = snake_to_pascal(summary)
        summary_json = json.dumps(payload).encode("utf-8")
        encoded_url = f"{server_url}/api/results/upload"
        req = urllib.request.Request(
            encoded_url,
            data=summary_json,
            headers={"Content-Type": "application/json"},
            method="POST",
        )
        with urllib.request.urlopen(req, timeout=30) as resp:
            response_body = resp.read().decode("utf-8")
            print(f"  サーバーレスポンス: {response_body}")

        # 画像をアップロード (ASP.NET Core: /api/results/{runId}/image?testName=...&kind=...)
        run_id = summary.get("run_id", "")
        for test_result in summary.get("results", []):
            test_name = test_result["test_name"]
            _upload_image(server_url, run_id, test_name, "diff", test_result.get("diff_image", ""))
            _upload_image(server_url, run_id, test_name, "reference", test_result.get("reference_image", ""))
            _upload_image(server_url, run_id, test_name, "test", test_result.get("test_image", ""))

    except Exception as e:
        print(f"  警告: サーバーへのアップロードに失敗しました: {e}", file=sys.stderr)


def main() -> int:
    parser = argparse.ArgumentParser(description="画像テスト実行スクリプト")
    parser.add_argument("--reference-dir", required=True, help="参照画像のディレクトリ")
    parser.add_argument("--test-dir", required=True, help="テスト画像のディレクトリ")
    parser.add_argument("--output-dir", required=True, help="結果の出力ディレクトリ")
    parser.add_argument("--flip-compare-build", required=True, help="flip_compareのビルドディレクトリ")
    parser.add_argument("--threshold", type=float, default=0.05, help="合否判定の閾値 (デフォルト: 0.05)")
    parser.add_argument("--server-url", default="", help="結果アップロード先のサーバーURL")
    parser.add_argument("--run-id", default="", help="CI実行ID (GitHub Actions run ID など)")
    parser.add_argument("--pr-number", default="", help="PRのナンバー")
    parser.add_argument("--commit-sha", default="", help="コミットSHA")
    parser.add_argument("--branch", default="", help="ブランチ名")
    parser.add_argument("--repo", default="", help="リポジトリ名 (owner/repo)")
    parser.add_argument(
        "--vcs-provider",
        default="",
        help="VCSプロバイダ名 (github / gitlab)。未指定時は環境変数から自動判定",
    )
    args = parser.parse_args()

    reference_dir = Path(args.reference_dir)
    test_dir = Path(args.test_dir)
    output_dir = Path(args.output_dir)

    if not reference_dir.exists():
        print(f"エラー: 参照ディレクトリが存在しません: {reference_dir}", file=sys.stderr)
        return 1

    if not test_dir.exists():
        print(f"エラー: テストディレクトリが存在しません: {test_dir}", file=sys.stderr)
        return 1

    # flip_compareを検索
    try:
        flip_compare_path = find_flip_compare(Path(args.flip_compare_build))
    except FileNotFoundError as e:
        print(f"エラー: {e}", file=sys.stderr)
        return 1

    print(f"flip_compare: {flip_compare_path}")

    # テストペアを収集
    test_pairs = collect_test_pairs(reference_dir, test_dir)
    if not test_pairs:
        print("警告: テストペアが見つかりませんでした。", file=sys.stderr)
        return 0

    print(f"\n{len(test_pairs)}件のテストを実行します。")

    # 各テストを実行
    results = []
    for test_name, ref_path, test_path in test_pairs:
        print(f"\n[{test_name}] 実行中...")
        test_output_dir = output_dir / test_name.replace("/", os.sep)
        result = run_single_test(
            flip_compare_path,
            ref_path,
            test_path,
            test_output_dir,
            test_name,
            args.threshold,
        )
        results.append(result)

    # サマリーを作成
    passed_count = sum(1 for r in results if r.get("passed", False))
    failed_count = len(results) - passed_count
    all_passed = failed_count == 0

    def detect_vcs_provider() -> str:
        if args.vcs_provider:
            return args.vcs_provider.lower()
        if os.environ.get("GITLAB_CI", "") == "true":
            return "gitlab"
        return "github"

    run_id = args.run_id or os.environ.get("GITHUB_RUN_ID", os.environ.get("CI_PIPELINE_ID", "local"))
    summary = {
        "run_id": run_id,
        "pr_number": args.pr_number or os.environ.get("PR_NUMBER", ""),
        "commit_sha": args.commit_sha or os.environ.get("GITHUB_SHA", ""),
        "branch": args.branch or os.environ.get("GITHUB_HEAD_REF", ""),
        "repo": args.repo or os.environ.get("GITHUB_REPOSITORY", ""),
        "vcs_provider": detect_vcs_provider(),
        "total": len(results),
        "passed": passed_count,
        "failed": failed_count,
        "all_passed": all_passed,
        "results": results,
    }

    # サマリーJSONを保存
    output_dir.mkdir(parents=True, exist_ok=True)
    summary_path = output_dir / "summary.json"
    with open(summary_path, "w", encoding="utf-8") as f:
        json.dump(summary, f, indent=2, ensure_ascii=False)

    print(f"\n=== テスト結果サマリー ===")
    print(f"合計: {len(results)}, 合格: {passed_count}, 不合格: {failed_count}")
    for r in results:
        status = "✓ 合格" if r.get("passed", False) else "✗ 不合格"
        print(f"  {status}: {r['test_name']} (mean={r.get('mean_error', 'N/A'):.4f})")

    print(f"\nサマリーJSON: {summary_path}")

    # サーバーにアップロード
    server_url = args.server_url or os.environ.get("FLIP_SERVER_URL", "")
    if server_url:
        print(f"\n結果をサーバーにアップロード中: {server_url}")
        upload_results(server_url, summary, output_dir)
        print(f"  レビューURL: {server_url}/results/{run_id}")
    else:
        print("\nFLIP_SERVER_URL が設定されていないため、アップロードをスキップします。")

    return 0 if all_passed else 1


if __name__ == "__main__":
    sys.exit(main())
