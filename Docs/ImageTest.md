# FLIP 画像テストシステム

[NVlabs/flip](https://github.com/NVlabs/flip) を使用したレンダリング画像の差分テスト・レビューシステムです。

## アーキテクチャ

```
PR 作成
 ↓
GitHub Actions (CI) → flip_compare で画像比較 → 結果を Web サーバーにアップロード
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
        │   ├── CMakeLists.txt
        │   ├── FlipCompare.h
        │   ├── FlipCompare.cpp
        │   └── main.cpp
        ├── web_app/                ← ASP.NET Core 8 + React (TypeScript) Web アプリ
        │   ├── ImageTest.WebApp.csproj
        │   ├── Program.cs                 ← `class Program` 従来方式エントリポイント
        │   ├── Controllers/
        │   │   └── ResultsController.cs
        │   ├── Data/
        │   │   └── AppDbContext.cs
        │   ├── Hubs/
        │   │   └── TestRunHub.cs   ← SignalR リアルタイム通知
        │   ├── Models/
        │   │   ├── TestRun.cs
        │   │   └── TestResult.cs
        │   ├── Services/
        │   │   └── Vcs/
        │   │       ├── Abstractions/      ← IVcsProvider などの抽象化
        │   │       ├── GitHub/
        │   │       ├── GitLab/
        │   │       └── Resolver/
        │   └── ClientApp/          ← React + TypeScript + Vite
        │       ├── src/
        │       │   ├── App.tsx
        │       │   ├── api/client.ts
        │       │   ├── hooks/useTestRunHub.ts
        │       │   └── components/
        │       │       ├── RunList.tsx
        │       │       ├── RunReview.tsx
        │       │       ├── TestCard.tsx
        │       │       └── ImageSlider.tsx
        │       └── package.json
        └── scripts/
            ├── run_image_tests.py    ← CI 実行スクリプト
            └── update_reference.py  ← 参照画像更新スクリプト

Engine/Thirdparty/
└── flip/                           ← NVlabs/flip サブモジュール

.github/workflows/
└── ImageTest.yml                   ← CI ワークフロー
```

## 技術スタック

| レイヤー | 技術 | 理由 |
|----------|------|------|
| バックエンド | **ASP.NET Core 8** | Horde と同スタック、高スケール性、EF Core で DB 切り替え容易 |
| リアルタイム | **SignalR** | テスト進捗のプッシュ通知 (Horde と同様) |
| データベース | **EF Core + SQLite** | 開発は SQLite、本番は PostgreSQL / SQL Server へ移行可能 |
| フロントエンド | **React + TypeScript + Vite** | 型安全 SPA、Horde Dashboard と同様の構成 |
| 画像比較 | **NVlabs/FLIP** | 人間の視覚特性を考慮した差分評価 |
| C++ ツール | **flip_compare** | FLIP を呼び出すコマンドラインラッパー |

## コンポーネント詳細

### 1. flip_compare (C++ ツール)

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

**終了コード:** `0`=合格 / `1`=不合格 / `2`=引数エラー / `3`=実行エラー

### 2. ASP.NET Core Web アプリ

#### 開発環境での起動

```bash
# バックエンド
cd Engine/Tools/ImageTest/web_app
dotnet run

# フロントエンド (別ターミナル)
cd Engine/Tools/ImageTest/web_app/ClientApp
npm install
npm run dev
```

#### 本番ビルド

```bash
# React をビルド
cd Engine/Tools/ImageTest/web_app/ClientApp
npm run build

# ASP.NET Core で配信
cd ..
dotnet publish -c Release
```

#### 環境変数

| 変数名 | 説明 |
|--------|------|
| `GITHUB_TOKEN` | GitHub 連携用トークン |
| `GITLAB_TOKEN` | GitLab 連携用トークン |
| `FLIP_SERVER_URL` | このサーバー自身の外部 URL |

#### API エンドポイント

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
| WS | `/hubs/testrun` | SignalR: リアルタイム更新 |

#### SignalR イベント

| イベント | 説明 |
|----------|------|
| `RunUpdated` | 結果がアップロードされた |
| `RunStatusChanged` | Approve / Reject された |

## VCS 連携の拡張設計

VCS 連携は `IVcsProvider` で抽象化されており、現在は以下を実装しています。

- `GitHubVcsProvider`: Deployment Status 更新 + PRコメント
- `GitLabVcsProvider`: MRコメント（Deployment Status は拡張ポイント）

`run_image_tests.py` は `vcs_provider` を送信し、サーバー側は `IVcsProviderResolver` でプロバイダを選択します。  
これにより GitHub 固定実装ではなく、将来的な Bitbucket/Gitea 追加にも同じ設計で対応可能です。

### 3. React フロントエンド

- **RunList**: テストラン一覧ページ
- **RunReview**: 特定ランのレビューページ（参照/テスト/FLIP差分の3枚並列 + スライダー比較）
- **TestCard**: テストケースの折りたたみカード
- **ImageSlider**: ドラッグで参照↔テスト画像をオーバーレイ比較

SignalR で自動リアルタイム更新されるため、CI が結果をアップロードするとページが自動更新されます。

## CI セットアップ

### 1. GitHub Environments の設定

**Settings → Environments** で `image-review` 環境を作成し、**Required reviewers** にレビュアーを追加します。

### 2. Secrets の設定

| Secret 名 | 説明 |
|-----------|------|
| `FLIP_SERVER_URL` | Web サーバーの URL（例: `https://your-server.example.com`） |

### 3. Web サーバーのデプロイ

```bash
cd Engine/Tools/ImageTest/web_app/ClientApp && npm run build
cd ..
GITHUB_TOKEN=<your_token> FLIP_SERVER_URL=https://your-server.example.com dotnet run -c Release
```

## 参照画像の更新

```bash
python Engine/Tools/ImageTest/scripts/update_reference.py \
  --test-dir /tmp/test_images \
  --reference-dir Engine/Tests/ImageTest/Reference

# プレビュー
python ... --dry-run
```

## DB のスケールアウト (SQLite → PostgreSQL)

`Program.cs` の以下を変更するだけで移行できます:

```csharp
// SQLite (現在)
builder.Services.AddDbContext<AppDbContext>(opt =>
    opt.UseSqlite($"Data Source={dbPath}"));

// PostgreSQL へ変更
builder.Services.AddDbContext<AppDbContext>(opt =>
    opt.UseNpgsql(builder.Configuration.GetConnectionString("DefaultConnection")));
```

## Git LFS の推奨

```bash
git lfs install
git lfs track "Engine/Tests/ImageTest/Reference/**/*.png"
git add .gitattributes
```
