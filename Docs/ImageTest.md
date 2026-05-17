# FLIP 画像テストシステム

[NVlabs/flip](https://github.com/NVlabs/flip) を使用したレンダリング画像の差分テスト・レビューシステムです。

## アーキテクチャ

```
PR 作成
 ↓
GitHub Actions (CI) → flip_compare で画像比較 → C# CLI で結果アップロード
                                                    ↓
                                     ASP.NET Core + React Web アプリ (差分表示)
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
│       └── Reference/              ← 参照画像（ゴールデン）
└── Tools/
    └── ImageTest/
        ├── CMakeLists.txt
        ├── flip_compare/           ← C++ コマンドラインツール
        ├── ImageTest.Cli/          ← C# CLI（System.CommandLine）
        │   └── Program.cs
        ├── web_app/                ← ASP.NET Core 8 + React (TypeScript) Web アプリ
        │   ├── Controllers/
        │   │   └── ResultsController.cs
        │   ├── Storage/
        │   │   ├── IRunStore.cs
        │   │   ├── FileRunStore.cs
        │   │   └── StoredRun.cs
        │   └── ClientApp/
        └── scripts/
            └── update_reference.py

.github/workflows/
└── ImageTest.yml                   ← CI ワークフロー
```

## 技術スタック

| レイヤー | 技術 | 理由 |
|----------|------|------|
| バックエンド | **ASP.NET Core 8** | Horde と同スタック、高スケール性 |
| リアルタイム | **SignalR** | テスト進捗のプッシュ通知 |
| 永続化 | **フォルダベース(JSON + 画像)** | DB 非依存、ネットワークドライブ運用に対応 |
| フロントエンド | **React + TypeScript + Vite** | 型安全 SPA |
| 画像比較 | **NVlabs/FLIP** | 人間の視覚特性を考慮した差分評価 |
| C++ ツール | **flip_compare** | FLIP を呼び出すコマンドラインラッパー |
| CI 実行ツール | **ImageTest.Cli (C#)** | Python 依存を排除し CI と統合 |

## 1. flip_compare (C++ ツール)

### ビルド方法

```bash
cmake -S Engine/Tools/ImageTest -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

## 2. ImageTest.Cli (C#)

### ビルド

```bash
dotnet build Engine/Tools/ImageTest/ImageTest.Cli/ImageTest.Cli.csproj -c Release
```

### 実行（比較 + summary生成）

```bash
dotnet run --project Engine/Tools/ImageTest/ImageTest.Cli/ImageTest.Cli.csproj -c Release -- \
  run \
  --reference-dir Engine/Tests/ImageTest/Reference \
  --test-dir /tmp/test_images \
  --output-dir /tmp/flip_results \
  --flip-compare-build /tmp/flip_compare_build \
  --threshold 0.05
```

### 実行（既存summaryのアップロードのみ）

```bash
dotnet run --project Engine/Tools/ImageTest/ImageTest.Cli/ImageTest.Cli.csproj -c Release -- \
  upload \
  --summary-file /tmp/flip_results/summary.json \
  --output-dir /tmp/flip_results \
  --server-url https://your-server.example.com
```

## 3. ASP.NET Core Web アプリ

### 開発環境での起動

```bash
cd Engine/Tools/ImageTest/web_app
dotnet run
```

### ストレージ設定

`Storage.ResultsRootPath` を指定すると、`results` 配下ではなくその絶対パス/UNCパスを利用します。

```json
{
  "Storage": {
    "ResultsRootPath": "\\\\fileserver\\imagetest",
    "ResultsDirectoryName": "results",
    "RunMetadataFileName": "run.json"
  }
}
```

- `ResultsRootPath` が空: `web_app/results` を使用
- `ResultsRootPath` が指定あり: 指定先を使用（ネットワークドライブ対応）

## API エンドポイント

| メソッド | パス | 説明 |
|--------|------|------|
| `POST` | `/api/results/upload` | CI から結果サマリーをアップロード |
| `POST` | `/api/results/{runId}/image?testName=&kind=` | 画像アップロード (kind: diff/reference/test) |
| `GET` | `/api/results` | 全ランの一覧 |
| `GET` | `/api/results/{runId}` | 特定ランの結果 |
| `GET` | `/api/results/{runId}/images?testName=` | 画像 URL を返す |
| `GET` | `/api/results/{runId}/image/{reference|test|diff}?testName=` | 画像ファイルを返す |
| `POST` | `/api/results/{runId}/approve` | Approve |
| `POST` | `/api/results/{runId}/reject` | Reject |

## CI セットアップ

- workflow は `build-and-compare` 単一ジョブ内で以下を順に実行します。
  1. `flip_compare` ビルド
  2. `ImageTest.Cli run` で比較と summary 生成
  3. アーティファクト保存
  4. `ImageTest.Cli upload` で結果アップロード
  5. PR コメント投稿

## 参照画像の更新

```bash
python Engine/Tools/ImageTest/scripts/update_reference.py \
  --test-dir /tmp/test_images \
  --reference-dir Engine/Tests/ImageTest/Reference
```
