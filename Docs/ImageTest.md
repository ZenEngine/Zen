# FLIP 画像テストシステム

[NVlabs/flip](https://github.com/NVlabs/flip) を使用したレンダリング画像の差分テスト・レビューシステムです。

## アーキテクチャ

```
PR 作成
 ↓
GitHub Actions (CI) → flip_compare で画像比較 → 結果を Web サーバーにアップロード
                                                    ↓
                                              Web アプリ (差分表示)
                                                    ↓
                                        レビュアーが Approve / Reject
                                                    ↓
                                   (Approve) PR マージ可能 / (Reject) 修正要求
```

## ディレクトリ構成

```
Engine/
├── Tests/
│   └── ImageTest/
│       └── Reference/          ← 参照画像（ゴールデン）
└── Tools/
    └── ImageTest/
        ├── CMakeLists.txt
        ├── flip_compare/       ← C++ コマンドラインツール
        │   ├── CMakeLists.txt
        │   ├── FlipCompare.h
        │   ├── FlipCompare.cpp
        │   └── main.cpp
        ├── web_server/         ← Python Web サーバー
        │   ├── server.py
        │   ├── requirements.txt
        │   └── static/
        │       ├── index.html
        │       ├── app.js
        │       └── style.css
        └── scripts/
            ├── run_image_tests.py    ← CI 実行スクリプト
            └── update_reference.py  ← 参照画像更新スクリプト

Engine/Thirdparty/
└── flip/                       ← NVlabs/flip サブモジュール

.github/workflows/
└── ImageTest.yml               ← CI ワークフロー
```

## コンポーネント詳細

### 1. flip_compare (C++ ツール)

NVlabs/FLIP ライブラリを使って2枚の画像を比較するコマンドラインツールです。

#### ビルド方法

```bash
cmake -S Engine/Tools/ImageTest -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

#### 使い方

```bash
flip_compare \
  --reference Engine/Tests/ImageTest/Reference/GBufferAlbedo.png \
  --test /tmp/test_images/GBufferAlbedo.png \
  --output /tmp/flip_results/GBufferAlbedo \
  --name GBufferAlbedo \
  --threshold 0.05
```

**引数:**

| 引数 | 説明 |
|------|------|
| `--reference` | 参照画像パス (.png) |
| `--test` | テスト画像パス (.png) |
| `--output` | 出力ディレクトリ |
| `--name` | テスト識別名 |
| `--threshold` | 合否判定の閾値（デフォルト: 0.05） |

**出力ファイル:**

- `{name}_result.json` — テスト結果（誤差統計・合否）
- `{name}_flip.png` — FLIP 差分画像（マグマカラーマップ）

**終了コード:**

| コード | 意味 |
|--------|------|
| `0` | テスト合格 |
| `1` | テスト不合格（mean_error > threshold） |
| `2` | 引数エラー |
| `3` | 実行エラー |

**result.json 出力例:**

```json
{
  "test_name": "GBufferAlbedo",
  "mean_error": 0.003,
  "max_error": 0.12,
  "percentile_p95": 0.08,
  "threshold": 0.05,
  "passed": true,
  "width": 1920,
  "height": 1080,
  "reference_image": "reference/GBufferAlbedo.png",
  "test_image": "test/GBufferAlbedo.png",
  "diff_image": "diff/GBufferAlbedo_flip.png"
}
```

### 2. run_image_tests.py (CI スクリプト)

CI から呼び出す画像テスト実行スクリプトです。

```bash
python Engine/Tools/ImageTest/scripts/run_image_tests.py \
  --reference-dir Engine/Tests/ImageTest/Reference \
  --test-dir /tmp/test_images \
  --output-dir /tmp/flip_results \
  --flip-compare-build ./build \
  --threshold 0.05 \
  --server-url https://your-server.example.com \
  --run-id 12345 \
  --pr-number 42 \
  --commit-sha abc1234 \
  --branch feature/my-feature \
  --repo owner/repo
```

### 3. Web サーバー (FastAPI)

画像テスト結果を管理・表示する Web サーバーです。

#### 起動方法

```bash
cd Engine/Tools/ImageTest/web_server
pip install -r requirements.txt
python server.py
```

環境変数:

| 変数名 | 説明 |
|--------|------|
| `PORT` | ポート番号（デフォルト: 8080） |
| `GITHUB_TOKEN` | GitHub API トークン（Approve/Reject 時に使用） |
| `FLIP_SERVER_URL` | このサーバー自身の外部 URL |

#### API エンドポイント

| メソッド | パス | 説明 |
|--------|------|------|
| `POST` | `/api/results/upload` | CI から結果をアップロード |
| `GET` | `/api/results` | 全ランの一覧 |
| `GET` | `/api/results/{run_id}` | 特定ランの結果 |
| `POST` | `/api/results/{run_id}/approve` | Approve |
| `POST` | `/api/results/{run_id}/reject` | Reject |

### 4. Web クライアント

- ブラウザでテスト結果を表示・比較するシンプルな HTML/CSS/JS クライアント
- 参照画像・テスト画像・FLIP 差分の3枚並列表示
- スライダーによるオーバーレイ比較
- Approve / Reject ボタン（GitHub API 経由で PR ステータスを更新）

## CI セットアップ

### 1. GitHub Environments の設定

GitHub リポジトリの **Settings → Environments** で `image-review` 環境を作成し、
**Required reviewers** に画像テストのレビュアーを追加します。

この設定により:
- `await-image-review` ジョブが Approve されるまで停止
- GitHub の PR マージボタンが `await-image-review` ジョブの完了を待つ

### 2. Secrets の設定

| Secret 名 | 説明 |
|-----------|------|
| `FLIP_SERVER_URL` | Web サーバーの URL（例: `https://your-server.example.com`） |

### 3. Web サーバーのデプロイ

画像テスト結果を表示する Web サーバーを常時起動してください。
（クラウドサービス、VPS 等）

```bash
# 例: systemd サービスとして起動
cd Engine/Tools/ImageTest/web_server
pip install -r requirements.txt
GITHUB_TOKEN=<your_token> FLIP_SERVER_URL=https://your-server.example.com python server.py
```

## 参照画像の更新

テスト結果を新しい参照画像（ゴールデン）として登録するには:

```bash
python Engine/Tools/ImageTest/scripts/update_reference.py \
  --test-dir /tmp/test_images \
  --reference-dir Engine/Tests/ImageTest/Reference

# プレビュー（実際にはコピーしない）
python Engine/Tools/ImageTest/scripts/update_reference.py \
  --test-dir /tmp/test_images \
  --reference-dir Engine/Tests/ImageTest/Reference \
  --dry-run
```

更新後は Git にコミットしてください。

## Git LFS の推奨

参照画像のサイズが大きくなる場合は Git LFS の使用を推奨します:

```bash
git lfs install
git lfs track "Engine/Tests/ImageTest/Reference/**/*.png"
git add .gitattributes
git commit -m "chore: Git LFS で参照画像を管理"
```
