# TestHub — テストの入口・結果・比較・基準の一本化

作成: 2026-10-02。状態: **設計(未実装)**。
関連: `GameVerificationLoop.md` §9(PlayTest)・`RenderCheck.md`(実レベルの撮影と比較)・`Testing setup`(GoogleTest)・
`Operations.md`(入口)・`AgentOperations.md`(AI 向けの操作)・`Docs/Baselines/Terrain`(既存の基準画像)。

テストの**本体は役割ごとに分けたまま**、外側(入口・結果の形・画像の比較・基準の承認)を 1 つにする。
AI が「一覧を取る → 選んで回す → 同じ形の結果を読む → 直す」を、テストの種類を意識せずに回せることが目的。

## 1. テストの種類(本体は分けたまま)

| 種類 | 確かめるもの | 本体 | 正解 |
|---|---|---|---|
| `gtest` | 部品・描画機能の単体(固定の小さなシーン) | C++ GoogleTest(`Zen-*Tests.exe`) | テスト内の独立した期待値。描画機能は承認済みの基準画像も(§6) |
| `render` | 実レベルを本番の経路で撮った絵 | RenderCheck(撮影ごとに Zen-Entry を起動) | 条件を変えた別の撮影(既存)と、承認済みの基準画像(§6) |
| `playtest` | ゲームプレイの数値 | C# `[PlayTest]`(ランタイム内) | 期待値と基準値(`GameVerificationLoop.md` §9) |

### 1.1 一本化しない理由(PlayTest に寄せない)

`GameVerificationLoop.md` §9.4.1 のとおり、ランタイム内の C# の流れでロードや撮影を待つと、テスト自身の取り消し・時計の不定・
撮影の取り違えが起きる。RenderCheck は撮影ごとにプロセスを起動し、起動引数の仕組みで時刻を止めて待つので、構造で避けている。
GoogleTest は描画パイプラインを直接回すので、ゲームの寿命と関係なく速く決定的に回る。それぞれの強みを残す。

逆に、GoogleTest の中で実アセットを組み立てることもしない(`RenderCheck.md` §7: 本番と別の経路を確かめることになる)。

## 2. 入口

| 操作 | 中身 |
|---|---|
| `test.list [--kind] [--tag] [--json]` | 全種類のテストを同じ形で列挙する(§3) |
| `test.run <id...> \| --tag <t> \| --kind <k> \| --all [--json]` | 選んだテストを種類ごとのランナーへ振り分けて回し、共通形式の結果(§4)と要約を返す |
| `test.baseline <id> --from <runId>` | 基準の更新を**提案**する(差分を添えた承認待ちの記録を作るだけ。§6.3) |
| (承認) | Operations には無い。エディタの画面だけ(§6.3) |

- Operations として定義し、CLI(`zen test ...`)と MCP の両方から同じように使える。種類ごとの既存の入口(`Verify.ps1`、
  `Invoke-RenderCheck.ps1`、`playtest.run`)は当面残し、`test.*` はそれらを呼ぶ形から始める。
- `Verify.ps1` は `test.run` の結果を表に載せる側へ移る(段階 3)。

### 2.1 id

`<kind>:<名前>`。例: `gtest:RendererTests/FullPipelineStability.CookedSceneImageIsFrameStableWithVisBuffer`、
`render:texture-streaming`、`playtest:move.accel90[walk]`。

- `render` の**テストの単位はシナリオ**。シナリオの中の検査は `checks[]`(§4)として結果に出る。
  - 検査だけを選ぶ(`render:texture-streaming#exact-full-forceTop`)と、ランナーはその検査に加えて、**その検査が依存する感度の確認**
    (同じ条件の組に置いた `differs` の負例。`RenderCheck.md` §4)も必ず撮って実行する。結果は `partial: true` とし、シナリオ全体の合格とは区別する。
  - 検査の id: シナリオ形式 version 3 で検査に `id` を必須にし、シナリオ内の一意性をランナーが起動前に検査する。
    version 1 / 2 の検査は `<type>-<a>-<b>`(または `<type>-<image>`)から作り、衝突すれば起動前に失敗にして `id` を書くよう促す
    (並び順の連番は使わない = 並べ替えで id が変わらない)。基準画像・履歴・`repro` はこの id に結び付ける。**`golden` 検査は version 3 でだけ書ける**。
- `gtest` はテスト名のフィルタへ写す。

## 3. 一覧の形

```json
{ "tests": [
  { "id": "playtest:move.accel90[walk]", "kind": "playtest", "tags": ["move"],
    "requires": ["play"], "timeout": { "ticks": 600, "seconds": 60 }, "lastDurationSeconds": 4.2,
    "source": { "file": "Game/Tests/Move.cs", "line": 12 } },
  { "id": "render:texture-streaming", "kind": "render", "tags": ["streaming", "gpu"],
    "requires": ["gpu", "cookedAssets"], "timeout": { "seconds": 300 },
    "source": { "file": "Engine/Tools/RenderCheck/Scenarios/texture-streaming.json" } } ] }
```

- `requires`: `gpu`(GPU デバイス)・`cookedAssets`(実アセット)・`play`(Play 中のランタイム)など。
  **満たさないときの扱いは選び方で変わる**(黙って緑にしない。`RenderCheck.md` §3 と `Verify.ps1` がテスト exe へ渡す `--require-gpu` を引き継ぐ):

  | 選び方 | 前提が満たされない |
  |---|---|
  | 名前・id・`--kind` で**明示的に**選んだ | `error`(`kind: requirementMissing`) |
  | `--tag` / `--all` で選んだ | `error`(既定)。`--allow-skip gpu,cookedAssets` のように**明示して許した前提だけ** `skipped` |

  GPU の無い CI は `--allow-skip gpu,cookedAssets` を付けて回す(今の `-AllowGpuSkip` に当たる)。検証機は付けない。
- `source`: AI がテストを直すときに開く場所。

## 4. 結果の共通形式

```json
{ "runId": "20261002-101500-ab12", "buildId": "…", "environment": { "rhi": "d3d12", "gpuVendor": "nvidia", "gpu": "RTX 3070", "driver": "…" },
  "summary": { "passed": 12, "failed": 1, "error": 0, "timedOut": 0, "skipped": 3, "cancelled": 0 },
  "results": [
    { "id": "render:texture-streaming", "kind": "render", "status": "failed", "durationSeconds": 38.1,
      "checks": [
        { "id": "exact-full-forceTop", "status": "failed", "kind": "image.exact",
          "expected": "…/full.png", "actual": "…/forceTop.png", "diff": "…/exact-full-forceTop.diff.png",
          "metric": { "changedRatio": 0.0021 }, "limit": { "changedRatio": 0.0 } } ],
      "failures": [ { "kind": "image.exact", "check": "exact-full-forceTop", "message": "…" } ],
      "artifacts": [ "Saved/Tests/<runId>/render/texture-streaming/…" ],
      "log": { "path": "…/Zen-Entry.log", "excerpt": [ "…" ] },
      "repro": "zen test run render:texture-streaming#exact-full-forceTop" } ] }
```

| 項目 | 規則 |
|---|---|
| `status` | `passed` / `failed` / `error` / `timedOut` / `skipped` / `cancelled`。意味は `GameVerificationLoop.md` §9.4.5 と同じ(どう失敗したかを表し、誰のせいかは決めない)。重なったときの優先も同じ |
| `verdictFailed` | `failures[]` に判定の不合格(`kind` が `exception` 以外)が 1 つでもあれば true。**status とは独立**: 不合格の後に取り消された・時間切れになったテストは `status: cancelled` / `timedOut` かつ `verdictFailed: true`。終了コード(§5.2)はこちらも見る |
| `checks[]` | 判定 1 つごとの状態。テストの `status` は §5 の規則で集約する |
| `failures[]` | 失敗ごとに `kind`・期待値・実際の値・場所(取れる種類だけ: ファイルと行・tick・撮影名) |
| `artifacts` | 画像・差分画像・ログ。全て `Saved/Tests/<runId>/` の下 |
| `log.excerpt` | 失敗に関係する行(警告・エラー)だけ。全文はパス |
| `repro` | この 1 件をそのまま再実行するコマンド。決定性に関わる値(seed など)を含む |
| `environment` | 基準画像を選ぶ鍵(§6.2)と、結果を比べるときの前提 |

種類ごとの固有の項目(PlayTest の `hash` / `startTick`、RenderCheck の撮影フレーム・解像度、GoogleTest のテスト名)は `details` に入れる。

## 5. 集約の規則

### 5.1 check → テスト

- 1 つでも `failed` の check があれば `failed`。
- check の状態 `baselineMissing`(該当する環境の基準が無い): **既定ではテストを `failed` にも `passed` にもしない** — テストの status は
  他の check で決め、`baselineMissing` の数を結果に必ず出す。全ての check が `baselineMissing` なら、テストは `skipped`(理由
  `baselineMissing`)。
- 「基準が必須」の指定(`--require-baselines`、または検証機の設定)のときは `baselineMissing` を `failed` に数える。
  検証機の定期実行はこの指定で回す(新しい環境で全部の基準が無いのに緑になるのを防ぐ)。

### 5.2 テスト → 実行全体と終了コード

既存の終了コード(`OperationExitCode`: 0 成功・1 失敗・2 引数・3 エディタ未接続・4 eval 例外・5 タイムアウト・6 方針で拒否)と重ねない。

| 終了コード | 条件 |
|---|---|
| 0 | 全てのテストが `passed` か `skipped`(理由つきの `Skip` 指定・明示して許した前提の不足・`baselineMissing`)。`verdictFailed` が 0 |
| 10 | `failed` か `verdictFailed` が 1 以上。`error` / `timedOut` は 0 |
| 11 | `error` か `timedOut` が 1 以上 |
| 12 | 利用者による `cancelled` が 1 以上(他に失敗が無いとき。取り消された実行を成功と数えない) |
| 2 | 引数の誤り(既存) |
| 1 | ランナー自体が起動できない(ビルドが無い等。既存) |

- 終了コードに数えない取り消し: タイムアウトの処理が内部で出した取り消しは `timedOut` として扱う(利用者の取り消しと区別して記録する)。
- **結果を返しつつ 0 以外で終わる**ための Operations の契約を足す: 今は正常に返った結果は必ず `Success`(終了コード 0)、失敗は結果を持てない
  (`OperationInvoker` / `OperationOutcome`)。`OperationOutcome` に「結果あり・終了コード非 0」(検証の不合格)を足し、CLI と JSON-RPC の両方で
  結果の JSON と終了コードを返す。`Verify.ps1` は終了コードだけでなく要約も読み、両者が食い違えば失敗にする(結果の検査)。

## 6. 画像の比較と基準

### 6.1 比較の部品を 1 つにする

| 今 | 統合後 |
|---|---|
| RenderCheck: `Engine/Tools/RenderCheck/ImageCompare.cs`(変化画素の割合・最大差・PSNR・パレット。PowerShell が Add-Type で読み込む) | C# の共有ライブラリ(ZenEditor 側。名前は実装時)。RenderCheck のランナーもこれを使う |
| 地形の基準画像: `flip_compare.py`(NVIDIA FLIP・LDR。手動) | FLIP の LDR 版を同じライブラリに実装する。Python の手動実行をやめる |
| 雲の画質 A/B(`CloudImageAbTest`): 独自の指標・合否なし | 画像を書き出し、承認済みの基準との比較はランナー側の共有ライブラリで行う |

- 指標: 完全一致・変化画素の割合・PSNR(既存)・FLIP の平均と分位(新)。基準画像との比較は FLIP を既定にする
  (TAA などの揺れに対し、画素の差より人の見え方に近い。地形の基準で運用実績がある)。

**GoogleTest の中の判定は残す。外へ移すのは「承認済みの基準画像との比較」だけで、足すものであって置き換えではない。**

| 判定 | 置き場所 | 例 |
|---|---|---|
| テストの中で作った独立した期待値(画素の値・フレーム間の一致・宣言違反の数) | **GoogleTest の中(今のまま)**。単体の exe でも検出する | `FullPipelineStabilityTest` のフレーム間 `memcmp`、RhiTests の readback した画素値の `EXPECT` |
| 承認済みの基準画像との比較 | ランナー側(共有ライブラリ) | 描画機能の見た目の回帰 |
| 指標の報告だけ(合否なし) | 今のまま。基準との比較を足すかは個別に決める | `CloudImageAbTest` |

基準との比較をするテストは、画像を所定の場所(`Saved/Tests/<runId>/gtest/<テスト名>/<check>.png`)へ書き、比べる check の一覧(id と比べ方)を
JSON で書く。`test.run` がそれを読んで比較する。exe を直接実行したときは、テストの中の判定だけが効く(基準との比較は行わない)。

### 6.2 基準の置き場所

`Docs/Baselines/<kind>/<テスト名>/<環境>/<check>.png`(数値の基準は同じ場所の `<check>.json`)。

- 環境 = `<rhi>-<gpuVendor>`(例: `d3d12-nvidia`)。ドライバや型番の差は許容誤差で吸収する前提で、既定では鍵に入れない。
- 吸収できないと分かった check は、**check の側で必要な粒度を宣言する**(`baselineScope: "model"`)。宣言した粒度より粗い鍵の基準は使わない
  (型番の基準が無ければ `baselineMissing`。ベンダ共通の基準へは落ちない)。粒度を細かくしたときは、粗い鍵の基準をその check から外す。
- 既存の `Docs/Baselines/Terrain` は移行する(段階 4)。`history/` の運用(更新前の基準を日付つきで残す)は引き継ぐ。
- 基準と一緒に記録するもの: 比べ方と許容値・撮影の条件(解像度・決定性の設定の組)・撮った `buildId` と `environment`。
  比べ方か条件が変わったら、古い基準とは比べない(`baselineStale` として扱い、`baselineMissing` と同じ集約)。

### 6.3 更新と承認

- `test.run` は基準を書かない。
- `test.baseline <id> --from <runId>` は、新しい画像・旧い基準・差分画像・指標を並べた**提案**を `Saved/Tests/Proposals/<proposalId>/` に作るだけ。

**承認は Operations にしない。** 今の Operations は呼び出した主体(人か AI か)を区別できず(`OperationContext` に主体が無い)、
`Capabilities` はホスト単位で、MCP は全ての operation を列挙する(能力は説明文に付くだけ)。capability や引数を「人の証明」にはできない。

| 層 | 中身 |
|---|---|
| 承認の入口 | **エディタの画面だけ**(提案を開き、差分を見て承認ボタンを押す)。Operations の表に載せないので、CLI・JSON-RPC・MCP のどれからも呼べない |
| 承認の記録 | 承認は基準ファイルと一緒に `approval.json`(提案 id・元の runId・差分の指標・承認した時刻・理由)を書く |
| 確認 | 基準は git で管理する。基準の変更は差分としてレビューで人が見る。`approval.json` の無い基準の変更を `Verify.ps1` が警告する |

- これは**誤って AI が基準を書き換える経路を無くす**ための仕組みで、シェルを持つ AI がファイルを直接書き換えることまでは技術的に防げない
  (同じマシンで人と同じ権限で動くため)。そこは規約(AGENTS.md: AI が Golden を撮り直してテストを通さない)と、git の差分のレビューで守る。
- AI ができるのは提案まで(差分を見せて人に判断を仰ぐ)。

## 7. 決定性の設定の組

RenderCheck のシナリオごとに列挙している CVar(`RenderCheck.md` §2)を、名前つきの組にする。

| 組 | 中身 |
|---|---|
| `render.static` | `app.FixedDeltaSeconds`・`r.AA=0`・`r.AutoExposure=0`・時間方向に蓄積する効果の無効化・開発用表示の無効化 |
| (必要に応じて) | 時間方向の処理を有効にして N フレーム回してから撮る組(TAA 等の検証用) |

- 組は 1 か所(設定ファイル)に置き、RenderCheck のシナリオ・GoogleTest・PlayTest の終了時の撮影(`GameVerificationLoop.md` §9.4.7)が名前で参照する。
- 解像度はテストの指定で固定する。Zen-Entry に解像度の起動引数を足し、ユーザー設定(`ScriptBootSettings`)に依存させない。

## 8. RenderCheck の変更

廃止しない。外側の一本化に合わせて次を変える。

| 変更 | 中身 |
|---|---|
| ランナーを C# の CLI へ移す | `Invoke-RenderCheck.ps1`(PowerShell 5.1 + Add-Type)の処理を `ZenEditor.CLI` へ移し、`test.run` の `render` 種のランナーにする。シナリオの形式(version 1 / 2)とその検証・失敗の拾い方(`RenderCheck.md` §3)はそのまま |
| シーンのカメラから撮る | カメラの Entity に撮影のコンポーネント(撮影名・解像度・決定性の組・比べ方・タグ)を付け、cook 済みのレベルから列挙して撮れるようにする。シナリオに `"shotsFromLevel": true` で指定。座標で書く `camera.set` も残す |
| 基準画像との比較 | 検査の種類 `golden`(§6)を足す |
| 決定性の組 | `cvars` に組の名前を書けるようにする(§7) |

## 9. 段階

| 段 | 内容 | 完了条件 |
|---|---|---|
| 1 | 結果の共通形式(§4)と集約(§5)。結果つきで 0 以外を返す Operations の契約(§5.2)。PlayTest の結果を共通形式へ(`GameVerificationLoop.md` §9.4.8 の A)。RenderCheck の `report.json` を共通形式へ変換する層 | 既存の 3 種類の結果が同じ形で読める |
| 2 | `test.list` / `test.run`(既存の入口を呼ぶ形)と一覧の形(§3) | 種類を混ぜた `--tag` の実行が 1 つの要約を返す |
| 3 | 比較の共有ライブラリ(FLIP を含む)と RenderCheck のランナーの C# 化。`Verify.ps1` を `test.run` の利用側へ | RenderCheck の既存シナリオが C# のランナーで同じ結果になる(旧ランナーとの突き合わせ) |
| 4 | 基準の置き場所・提案とエディタでの承認(§6)・`golden` 検査(シナリオ version 3)・地形の基準の移行 | 基準との不一致が差分つきで返る。Operations の表に承認の操作が無いことをテストで確かめる。`approval.json` の無い基準の変更を Verify が警告する |
| 5 | GoogleTest の画像の書き出しと比較の結線・シーンのカメラからの撮影・決定性の組・解像度の起動引数 | 描画機能のテストが基準画像で回る。レベルのカメラを増やすと撮影が増える |

## 10. 未決

| # | 事項 | 推奨 |
|---|---|---|
| 1 | GPU の無い CI で何を回すか | 当面は `gtest` の GPU 不要分と `playtest` のヘッドレス(Null RHI。`GameVerificationLoop.md` §7.2 が前提)。`render` と画像は検証機だけ |
| 2 | 撮影のコンポーネントをゲームのビルドに含めるか | エディタと検証用のビルドだけ(出荷物から外す)。cook で落とすか、コンポーネントをエディタ専用にするかは実装時に決める |
| 3 | 基準画像を git に入れるか | 今の地形の基準と同じく `Docs/Baselines` に入れる。容量が問題になったら LFS を検討 |
