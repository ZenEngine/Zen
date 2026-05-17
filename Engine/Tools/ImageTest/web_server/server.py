#!/usr/bin/env python3
"""
server.py
FLIP画像テスト結果を管理・表示するWebサーバー。

エンドポイント:
  POST /api/results/upload                        - CIから結果をアップロード
  POST /api/results/{run_id}/{test_name}/diff_image      - 差分画像アップロード
  POST /api/results/{run_id}/{test_name}/reference_image - 参照画像アップロード
  POST /api/results/{run_id}/{test_name}/test_image      - テスト画像アップロード
  GET  /api/results                               - 全ランの一覧
  GET  /api/results/{run_id}                      - 特定ランの結果
  GET  /api/results/{run_id}/{test_name}/images   - 画像URLを返す
  POST /api/results/{run_id}/approve              - Approve (GitHub Deployment を success に)
  POST /api/results/{run_id}/reject               - Reject (GitHub Deployment を failure に)
  GET  /results/{run_id}                          - Webクライアント表示
  GET  /                                          - トップページ
"""

import json
import os
import sqlite3
import urllib.request
import urllib.error
from contextlib import contextmanager
from pathlib import Path
from typing import Generator

from fastapi import FastAPI, HTTPException, Request, Response
from fastapi.responses import FileResponse, HTMLResponse, JSONResponse
from fastapi.staticfiles import StaticFiles

# ============================================================
# 設定
# ============================================================
BASE_DIR = Path(__file__).parent
RESULTS_DIR = BASE_DIR / "results"
STATIC_DIR = BASE_DIR / "static"
DB_PATH = RESULTS_DIR / "image_test.db"

RESULTS_DIR.mkdir(parents=True, exist_ok=True)

# GitHub API トークン (GitHub Actions では GITHUB_TOKEN 環境変数から取得)
GITHUB_TOKEN = os.environ.get("GITHUB_TOKEN", "")
GITHUB_API_BASE = "https://api.github.com"

# ============================================================
# データベース
# ============================================================

def _get_db_connection() -> sqlite3.Connection:
    conn = sqlite3.connect(str(DB_PATH))
    conn.row_factory = sqlite3.Row
    conn.execute("PRAGMA journal_mode=WAL")
    return conn


@contextmanager
def db_conn() -> Generator[sqlite3.Connection, None, None]:
    conn = _get_db_connection()
    try:
        yield conn
        conn.commit()
    except Exception:
        conn.rollback()
        raise
    finally:
        conn.close()


def init_db() -> None:
    with db_conn() as conn:
        conn.executescript("""
            CREATE TABLE IF NOT EXISTS runs (
                run_id      TEXT PRIMARY KEY,
                pr_number   TEXT,
                commit_sha  TEXT,
                branch      TEXT,
                repo        TEXT,
                total       INTEGER,
                passed      INTEGER,
                failed      INTEGER,
                all_passed  INTEGER,
                status      TEXT DEFAULT 'pending',
                created_at  DATETIME DEFAULT CURRENT_TIMESTAMP
            );
            CREATE TABLE IF NOT EXISTS test_results (
                id              INTEGER PRIMARY KEY AUTOINCREMENT,
                run_id          TEXT,
                test_name       TEXT,
                mean_error      REAL,
                max_error       REAL,
                percentile_p95  REAL,
                threshold       REAL,
                passed          INTEGER,
                width           INTEGER,
                height          INTEGER,
                reference_image TEXT,
                test_image      TEXT,
                diff_image      TEXT,
                UNIQUE(run_id, test_name)
            );
            CREATE INDEX IF NOT EXISTS idx_test_results_run_id ON test_results(run_id);
        """)


# ============================================================
# FastAPI アプリ
# ============================================================

app = FastAPI(title="FLIP Image Test Server", version="1.0.0")

@app.on_event("startup")
def on_startup() -> None:
    init_db()


# ============================================================
# ユーティリティ
# ============================================================

def _image_dir(run_id: str, test_name: str) -> Path:
    safe_name = test_name.replace("/", os.sep).replace("..", "")
    return RESULTS_DIR / run_id / safe_name


def _call_github_api(method: str, path: str, body: dict | None = None) -> dict:
    """GitHub REST APIを呼び出す。"""
    if not GITHUB_TOKEN:
        raise RuntimeError("GITHUB_TOKEN が設定されていません。")
    url = f"{GITHUB_API_BASE}{path}"
    data = json.dumps(body).encode("utf-8") if body else None
    req = urllib.request.Request(url, data=data, method=method)
    req.add_header("Authorization", f"token {GITHUB_TOKEN}")
    req.add_header("Accept", "application/vnd.github+json")
    req.add_header("X-GitHub-Api-Version", "2022-11-28")
    if data:
        req.add_header("Content-Type", "application/json")
    try:
        with urllib.request.urlopen(req, timeout=15) as resp:
            return json.loads(resp.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        raise RuntimeError(f"GitHub API エラー {e.code}: {e.read().decode('utf-8')}") from e


def _update_deployment_status(repo: str, run_id: str, state: str, description: str, environment_url: str = "") -> None:
    """GitHub Deployment ステータスを更新する。"""
    # deployment_id を DB から取得できない場合はスキップ
    try:
        deployments = _call_github_api("GET", f"/repos/{repo}/deployments?ref={run_id}&environment=image-review")
        if not deployments:
            return
        deployment_id = deployments[0]["id"]
        body: dict = {
            "state": state,
            "description": description,
            "auto_inactive": False,
        }
        if environment_url:
            body["environment_url"] = environment_url
        _call_github_api("POST", f"/repos/{repo}/deployments/{deployment_id}/statuses", body)
    except Exception as e:
        print(f"[Server] Deployment ステータス更新スキップ: {e}")


def _post_pr_comment(repo: str, pr_number: str, body: str) -> None:
    """PRにコメントを投稿する。"""
    try:
        _call_github_api(
            "POST",
            f"/repos/{repo}/issues/{pr_number}/comments",
            {"body": body},
        )
    except Exception as e:
        print(f"[Server] PRコメント投稿スキップ: {e}")


# ============================================================
# API エンドポイント
# ============================================================

@app.post("/api/results/upload")
async def upload_results(request: Request) -> JSONResponse:
    """CIから結果サマリーJSONをアップロードする。"""
    try:
        summary = await request.json()
    except Exception:
        raise HTTPException(status_code=400, detail="JSONの解析に失敗しました。")

    run_id = summary.get("run_id")
    if not run_id:
        raise HTTPException(status_code=400, detail="run_id が必要です。")

    with db_conn() as conn:
        conn.execute(
            """
            INSERT OR REPLACE INTO runs
                (run_id, pr_number, commit_sha, branch, repo, total, passed, failed, all_passed, status)
            VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, 'pending')
            """,
            (
                run_id,
                summary.get("pr_number", ""),
                summary.get("commit_sha", ""),
                summary.get("branch", ""),
                summary.get("repo", ""),
                summary.get("total", 0),
                summary.get("passed", 0),
                summary.get("failed", 0),
                1 if summary.get("all_passed", False) else 0,
            ),
        )
        for result in summary.get("results", []):
            conn.execute(
                """
                INSERT OR REPLACE INTO test_results
                    (run_id, test_name, mean_error, max_error, percentile_p95, threshold,
                     passed, width, height, reference_image, test_image, diff_image)
                VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
                """,
                (
                    run_id,
                    result.get("test_name", ""),
                    result.get("mean_error", 0.0),
                    result.get("max_error", 0.0),
                    result.get("percentile_p95", 0.0),
                    result.get("threshold", 0.05),
                    1 if result.get("passed", False) else 0,
                    result.get("width", 0),
                    result.get("height", 0),
                    result.get("reference_image", ""),
                    result.get("test_image", ""),
                    result.get("diff_image", ""),
                ),
            )

    # サマリーJSONをファイルとしても保存
    run_dir = RESULTS_DIR / run_id
    run_dir.mkdir(parents=True, exist_ok=True)
    with open(run_dir / "summary.json", "w", encoding="utf-8") as f:
        json.dump(summary, f, indent=2, ensure_ascii=False)

    return JSONResponse({"status": "ok", "run_id": run_id})


@app.post("/api/results/{run_id}/{test_name:path}/diff_image")
async def upload_diff_image(run_id: str, test_name: str, request: Request) -> JSONResponse:
    """差分画像をアップロードして保存する。"""
    img_dir = _image_dir(run_id, test_name)
    img_dir.mkdir(parents=True, exist_ok=True)
    data = await request.body()
    with open(img_dir / "diff.png", "wb") as f:
        f.write(data)
    return JSONResponse({"status": "ok"})


@app.post("/api/results/{run_id}/{test_name:path}/reference_image")
async def upload_reference_image(run_id: str, test_name: str, request: Request) -> JSONResponse:
    """参照画像をアップロードして保存する。"""
    img_dir = _image_dir(run_id, test_name)
    img_dir.mkdir(parents=True, exist_ok=True)
    data = await request.body()
    with open(img_dir / "reference.png", "wb") as f:
        f.write(data)
    return JSONResponse({"status": "ok"})


@app.post("/api/results/{run_id}/{test_name:path}/test_image")
async def upload_test_image(run_id: str, test_name: str, request: Request) -> JSONResponse:
    """テスト画像をアップロードして保存する。"""
    img_dir = _image_dir(run_id, test_name)
    img_dir.mkdir(parents=True, exist_ok=True)
    data = await request.body()
    with open(img_dir / "test.png", "wb") as f:
        f.write(data)
    return JSONResponse({"status": "ok"})


@app.get("/api/results")
async def list_runs() -> JSONResponse:
    """全CIランの一覧を返す。"""
    with db_conn() as conn:
        rows = conn.execute(
            "SELECT * FROM runs ORDER BY created_at DESC LIMIT 100"
        ).fetchall()
    return JSONResponse([dict(row) for row in rows])


@app.get("/api/results/{run_id}")
async def get_run_results(run_id: str) -> JSONResponse:
    """特定CIランの結果一覧を返す。"""
    with db_conn() as conn:
        run = conn.execute("SELECT * FROM runs WHERE run_id = ?", (run_id,)).fetchone()
        if not run:
            raise HTTPException(status_code=404, detail="runが見つかりません。")
        results = conn.execute(
            "SELECT * FROM test_results WHERE run_id = ? ORDER BY test_name",
            (run_id,),
        ).fetchall()

    run_dict = dict(run)
    run_dict["results"] = [dict(r) for r in results]
    return JSONResponse(run_dict)


@app.get("/api/results/{run_id}/{test_name:path}/images")
async def get_test_images(run_id: str, test_name: str) -> JSONResponse:
    """テストの画像URLを返す。"""
    img_dir = _image_dir(run_id, test_name)
    base_url = f"/api/results/{run_id}/{test_name}/image"
    return JSONResponse({
        "reference": f"{base_url}/reference" if (img_dir / "reference.png").exists() else None,
        "test": f"{base_url}/test" if (img_dir / "test.png").exists() else None,
        "diff": f"{base_url}/diff" if (img_dir / "diff.png").exists() else None,
    })


@app.get("/api/results/{run_id}/{test_name:path}/image/reference")
async def get_reference_image(run_id: str, test_name: str) -> FileResponse:
    """参照画像を返す。"""
    path = _image_dir(run_id, test_name) / "reference.png"
    if not path.exists():
        raise HTTPException(status_code=404, detail="参照画像が見つかりません。")
    return FileResponse(str(path), media_type="image/png")


@app.get("/api/results/{run_id}/{test_name:path}/image/test")
async def get_test_image_file(run_id: str, test_name: str) -> FileResponse:
    """テスト画像を返す。"""
    path = _image_dir(run_id, test_name) / "test.png"
    if not path.exists():
        raise HTTPException(status_code=404, detail="テスト画像が見つかりません。")
    return FileResponse(str(path), media_type="image/png")


@app.get("/api/results/{run_id}/{test_name:path}/image/diff")
async def get_diff_image_file(run_id: str, test_name: str) -> FileResponse:
    """差分画像を返す。"""
    path = _image_dir(run_id, test_name) / "diff.png"
    if not path.exists():
        raise HTTPException(status_code=404, detail="差分画像が見つかりません。")
    return FileResponse(str(path), media_type="image/png")


@app.post("/api/results/{run_id}/approve")
async def approve_run(run_id: str, request: Request) -> JSONResponse:
    """
    CIランをApproveする。
    GitHub Deployment ステータスを success に更新してPRマージを許可する。
    """
    with db_conn() as conn:
        run = conn.execute("SELECT * FROM runs WHERE run_id = ?", (run_id,)).fetchone()
        if not run:
            raise HTTPException(status_code=404, detail="runが見つかりません。")
        conn.execute(
            "UPDATE runs SET status = 'approved' WHERE run_id = ?",
            (run_id,),
        )

    run_dict = dict(run)
    repo = run_dict.get("repo", "")
    pr_number = run_dict.get("pr_number", "")

    server_host = os.environ.get("FLIP_SERVER_URL", "")
    environment_url = f"{server_host}/results/{run_id}" if server_host else ""

    if repo:
        _update_deployment_status(
            repo, run_id, "success",
            f"画像テストがApproveされました (run_id: {run_id})",
            environment_url,
        )
        if pr_number:
            _post_pr_comment(
                repo, pr_number,
                f"✅ 画像テストがApproveされました。\n\nRun ID: `{run_id}`\n[テスト結果を確認]({environment_url})",
            )

    return JSONResponse({"status": "approved", "run_id": run_id})


@app.post("/api/results/{run_id}/reject")
async def reject_run(run_id: str, request: Request) -> JSONResponse:
    """
    CIランをRejectする。
    GitHub Deployment ステータスを failure に更新してPRマージをブロックする。
    """
    body = {}
    try:
        body = await request.json()
    except Exception:
        pass

    reason = body.get("reason", "画像テストがRejectされました。")

    with db_conn() as conn:
        run = conn.execute("SELECT * FROM runs WHERE run_id = ?", (run_id,)).fetchone()
        if not run:
            raise HTTPException(status_code=404, detail="runが見つかりません。")
        conn.execute(
            "UPDATE runs SET status = 'rejected' WHERE run_id = ?",
            (run_id,),
        )

    run_dict = dict(run)
    repo = run_dict.get("repo", "")
    pr_number = run_dict.get("pr_number", "")

    server_host = os.environ.get("FLIP_SERVER_URL", "")
    environment_url = f"{server_host}/results/{run_id}" if server_host else ""

    if repo:
        _update_deployment_status(
            repo, run_id, "failure",
            f"画像テストがRejectされました: {reason}",
            environment_url,
        )
        if pr_number:
            _post_pr_comment(
                repo, pr_number,
                f"❌ 画像テストがRejectされました。\n\n**理由:** {reason}\n\nRun ID: `{run_id}`\n[テスト結果を確認]({environment_url})",
            )

    return JSONResponse({"status": "rejected", "run_id": run_id, "reason": reason})


# ============================================================
# 静的ファイル・HTMLページ
# ============================================================

app.mount("/static", StaticFiles(directory=str(STATIC_DIR)), name="static")


@app.get("/results/{run_id}", response_class=HTMLResponse)
async def result_page(run_id: str) -> HTMLResponse:
    """特定ランのレビューページを返す。"""
    index_path = STATIC_DIR / "index.html"
    if not index_path.exists():
        raise HTTPException(status_code=404, detail="index.htmlが見つかりません。")
    return HTMLResponse(index_path.read_text(encoding="utf-8"))


@app.get("/", response_class=HTMLResponse)
async def top_page() -> HTMLResponse:
    """トップページを返す。"""
    index_path = STATIC_DIR / "index.html"
    if not index_path.exists():
        raise HTTPException(status_code=404, detail="index.htmlが見つかりません。")
    return HTMLResponse(index_path.read_text(encoding="utf-8"))


# ============================================================
# エントリーポイント
# ============================================================

if __name__ == "__main__":
    import uvicorn
    port = int(os.environ.get("PORT", "8080"))
    uvicorn.run("server:app", host="0.0.0.0", port=port, reload=False)
