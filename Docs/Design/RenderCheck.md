# RenderCheck — 実アセットの経路で撮った画像を比べる検証

描画機能の「壊れていないか」を、エディタや人の目なしに確かめるための仕組み。実行ファイル(`Zen-Entry`)を
本番と同じアセット経路(cooked レベル → マテリアル結線 → ストリーミング)で無人起動し、条件を変えて撮った
スクリーンショットどうしを比べる。最初の使い道はテクスチャストリーミングの検証(§5)。実装済み(2026-09-30)。

## 1. 位置づけ

| 検証 | 何を見るか | 正解 |
|---|---|---|
| GoogleTest(RendererTests 等) | パス・部品単体の正しさ | テスト内で組み立てた独立した期待値 |
| **RenderCheck(これ)** | 本番経路で撮った画像の一致・差 | **同じ実行ファイルで条件だけ変えた別の撮影**(その場で作る)。将来は承認済みの Golden 画像も(§7) |

- 条件間の比較は「整合性」の検証であって、両条件に共通する経路の不具合は見えない。その部分は独立した期待値を持つ
  単体テストが受け持つ(例: ストリーミングの読み込み・追い出し・表 = `TextureStreamerTest`)。
- 実アセット(`Samples/Sandbox` の cooked)を使うので、アセットの無い環境(CI)では回さない。検証機(GPU と cooked のある
  マシン)で `Verify.ps1 -RenderChecks` として回す。要求したのにアセットが無ければ **SKIP ではなく失敗**。

## 2. 決定性と収束(比較の前提)

同じ設定で 2 回撮った画像が画素単位で一致することを 2026-09-30 に Sponza で確認した。条件:

- `app.FixedDeltaSeconds`(固定の時間刻み)。壁時計だと同じフレーム番号でも時刻が違い、水面などが動く
  (固定なしでは画素の 14.5% が不一致だった)。
- 時間方向に蓄積する処理を止める: `r.AA=0`、`r.AutoExposure=0`(明るさは `r.AutoExposure.Compensation`)、
  `r.VolumetricClouds=0`、`r.VolumetricFog=0`、`r.SSR=0`、`r.VisBuffer.Occlusion=0`。
- 開発用の表示を消す: `stats.FPS=0`、`viewport.icons 0`、`viewport.viewaxes 0`(スクリーンショットは UI 込みの合成結果)。
- カメラは `camera.set` で固定。
- **収束を待ってから撮る**: `--screenshot-frame=N --screenshot-settle-frames=K --screenshot-max-wait=F`。N フレーム以降、
  次がすべて成り立つ状態が K フレーム続いたら撮る。F フレーム待っても成り立たなければ Entry がエラーを出して撮らずに
  終える(= 失敗)。`--exit-frame` はその上限で、撮ったら 30 フレーム後に終わる。
  - 読み込み中のリソース 0(`ResourceManager::CountInFlightLoads`。CPU bulk の読み直しを含む)・表示待ちのテクスチャ 0
  - ストリーミングが**要求を満たした**: 全テクスチャで直近の決定の目標 mip = 常駐 mip(`unsettledTextures` 0。取り出し口の I/O 待ち・
    予算による保留・追い出し待ちも不一致として残る)・転送中の mip 0・mip tail の読み込み 0・直近の読み込み/追い出し 0
  - **待っている間は時刻を進めない**(時間刻み 0)。待ち時間が実行ごとに違っても、撮影時のシミュレーション時刻は同じ。
    実際に撮ったフレームは `report.json` の `captures.<名前>.frame`。
- **全撮影を既定で 2 回撮って完全一致を確かめる**(`repeat: false` で個別に省ける。感度確認用の撮影など)。一致しなければ
  そのシナリオは INVALID(比較の失敗を機能のせいにしない)。

### 2.1 既知の非決定性(同じ設定の 2 回で画が一致しないことがある撮影。原因は未解決)
新しく見つけたらここに足す(撮影・差の大きさ・初出・調べたこと)。比べるときは「揺れの幅」を先に測り、それを超える差だけを結論に使う。

| 撮影 | 差の大きさ | 初出 | 調べたこと |
|---|---|---|---|
| Sponza(`sponzaCache` などの撮影。1280×720)| 2 つの決まった状態のどちらか。差 637〜640 画素(0.069%)・最大 4/255 | MeshletCookQuality.md §78.5 | エイリアス・未初期化の読み取り・非同期コンピュートとは無関係。パスの定数は 2 状態で同じ(§79.3)。全部常駐・スカイライトなしでも残り、影を切ると消える = SDSM の影の経路(MeshletCookQuality.md §89)|
| distant-shadows(`cam1_lit` / `cam2_lit`)| 0.647〜0.693%・最大 12/255(2026-11-04 は cam1_lit 0.001%、別の回に cam2_lit 0.390%・最大 10/255)| §78.5・§79.1・§85 | Sponza と同じ原因かは未確認 |
| Venice のライティング(c01〜c03。1920×1080・AA なし)| 数画素(0.000%)| MeshletCookQuality.md §81.1 | RenderCheck の比較では repeat なし + similar にした |
| Venice c03 の影(ライティングだけのビュー 30・主ビュー LOD0・影の T 2)| diff8 が 464 / 240 画素(基準に対して。同じ設定の 2 枚)| MeshletCookQuality.md §83.2 | 未調査。c01 / c02 の同じ撮影は一致 |
| Sponza の `sw-raster-tiles`(`fullHwFirst`)・`shadow-occlusion-equivalence`(`sponzaCpuFitOcc0`)| 357 / 667 / 940 画素(0.04〜0.10%)・ほぼ全部 ±1、最大 7/255。いくつかの決まった状態のどれか | 2026-11-05(HdrOutput.md §11 の作業中)| 正しい状態の画は変更の前後でバイト一致(変更のせいではない)。画面全体に散った ±1 = 全体に効く値がわずかに違う形。上の Sponza の行と同じ原因かは未確認 |
| `shadow-occlusion-equivalence` の `receiversOcc0` / `receiversOcc2Slices`(PL_ShadowReceivers)| 0.003%(約 28 画素)| 2026-11-05 | 未調査。単独で回し直すと一致することが多い |

## 3. 失敗の拾い方(黙って緑にしない)

| 起きること | 扱い |
|---|---|
| シナリオの版違い・必須項目の欠け・撮影や検査が空・存在しない撮影名の参照・未知の検査・許可する警告の pattern/reason が空や不正な正規表現 | 起動前に失敗 |
| プロジェクトが無い | 失敗 |
| `--cvars` の不明な名前・設定できない値(型不一致・ReadOnly・優先度で拒否)・`名前=値` 以外の形、`--exec-at` の不明なコマンド | ランナーが起動前に形式を検証し、Entry も警告(`ConsoleRegistry::ExecuteWithStatus`)→ 失敗 |
| レベルの解決・実体化の失敗 | Entry がエラー → 失敗 |
| アセットの読み込み失敗(依存の失敗を含む) | ResourceManager が警告 → 失敗 |
| ログのエラー・Fatal | 必ず失敗 |
| ログの警告 | **既定で失敗**。シナリオの `allowedWarnings`(正規表現 + 理由)に一致したものだけ許し、理由と回数を報告に残す |
| タイムアウト・終了コード非 0・スクリーンショットが無い | 失敗(撮影前に古い画像は消す) |
| 画像がほぼ真っ黒(`minNonBlackRatio`) | 失敗(レベル・カメラ・露出の誤り) |

## 4. 部品とシナリオの形

| 部品 | 場所 | 中身 |
|---|---|---|
| ランナー | `Engine/Tools/RenderCheck/Invoke-RenderCheck.ps1` | シナリオを検証し、撮影ごとに `Zen-Entry` を無人起動(タイムアウト付き)。画像・ログ・差分画像・`report.json` を `Saved/RenderCheck/<日時>/<シナリオ>/` へ。`-ScenarioPath` で任意のシナリオを回せる(わざと壊したシナリオで検出力を確かめる) |
| 比較 | `Engine/Tools/RenderCheck/ImageCompare.cs`(ランナーが読み込む) | 8bit RGBA の PNG どうしの比較(変化した画素の割合・最大差・PSNR)、差分画像、パレットによる分類 |
| シナリオ | `Engine/Tools/RenderCheck/Scenarios/*.json` | 下の形 |
| 入口 | `Verify.ps1 -RenderChecks [-RenderCheckFilter <名前>]` | 結果は `RenderCheck.<シナリオ>` の行として結果表に載る |

```json
{
  "version": 1,
  "name": "texture-streaming",
  "project": "Samples/Sandbox",
  "level": "/Game/Sponza/PL_Sponza",
  "frame": 300, "settleFrames": 30, "maxWaitFrames": 1800,
  "cvars": ["app.FixedDeltaSeconds=0.0166667", "stats.FPS=0", "r.AA=0"],
  "setup": ["viewport.icons 0", "viewport.viewaxes 0", "camera.set -8 1.6 -2.5 -90 -5"],
  "allowedWarnings": [{ "pattern": "<正規表現>", "reason": "<既知の理由と、いつ外すか>" }],
  "captures": {
    "full":     { "cvars": ["r.Streaming.Enabled=0"] },
    "forceTop": { "cvars": ["r.Streaming.ForceTopMip=0"] },
    "coarse":   { "cvars": ["r.Streaming.ForceTopMip=3"], "repeat": false },
    "mipView":  { "cvars": ["r.VisBuffer=1"], "setup": ["viewport.viewmode 39"], "nonBlackExempt": true }
  },
  "checks": [
    { "type": "exact",   "a": "full", "b": "forceTop" },
    { "type": "differs", "a": "full", "b": "coarse", "minChangedRatio": 0.05 },
    { "type": "palette", "image": "mipView", "tolerance": 3,
      "classes": { "under": [[242,229,38]], "over": [[38,76,242]], "match": [[38,204,64]] },
      "denominatorClasses": ["under", "over", "match"], "minCoverage": 0.1,
      "limits": { "under": { "maxRatio": 0.01 }, "other": { "maxRatio": 0.01 } } }
  ]
}
```

- 撮影の CVar・コンソール行は共通分の**後ろに足す**(同じ CVar なら撮影側が勝つ)。CVar に `,`、コンソール行に `;` `"` は使えない(区切り)。
- 検査:
  - `exact`: 全画素一致。
  - `differs`: 変化した画素(`threshold` 超)の割合 ≥ `minChangedRatio`。**比較の感度の保証**(比べている条件が本当に絵に効く)。
    同じ条件の組で `exact` や `similar` を置くときは、必ず対になる `differs` を置く。
  - `similar`: 変化した画素の割合 ≤ `maxChangedRatio`、PSNR ≥ `minPsnr`。
  - `palette`: 画素を色で分類する。`denominatorClasses` を置くと、上下限はその合計(判定対象の画素)に対する割合で見る
    (描画対象が欠けて対象外・未分類が増えても率が薄まらない)。`minCoverage` は判定対象の画素の下限、`other`(どの分類にも
    一致しない画素)は常に画像全体に対する割合。**負例**(わざと悪くした撮影で上下限が破れること)を同じシナリオに置く。
- 失敗した比較は差分画像(変化量を明るさにした画像)を出す。数値はすべて `report.json` に残す。
- 形式を変えるときは `version` を上げ、ランナーは知らない版を拒否する。

### 4.1 形式 version 2(2026-10-01。GltfFeatureTests.md §6.3)
ランナーは version 1 と 2 を受理する。version 2 で足したキー(version 1 のシナリオにあれば拒否 = 古い形式で黙って無視されない):
- 撮影の `level`: その撮影だけ別のレベルで撮る(省略 = シナリオの `level`)。`/Game/...` のソース(`<project>/Assets/...znasset`)が無ければ
  起動前に失敗。repeat も同じレベル。解決したレベルは `report.json` の `captures.<名前>.level`。
- 撮影の `knownGaps`: その撮影で既知の「エンジンが表現できない」差(文字列配列)。`report.json` に載せるだけで合否には使わない。
- 撮影の `cookedDir`(2026-11-04): リポジトリ相対の cooked の置き場。その撮影だけ `--cooked-dir` で読む(無ければ起動前に失敗)。
  cook の変種どうしを同じ視点で比べる(例: 木の作り方の試作 = MeshletCookQuality.md §81.1。置き場は `Engine/Tools/MeshletBench/c01_cook.py` が作る)。
- シナリオの `resolution`: `[幅, 高さ]`。撮った画像の寸法が違えば失敗(カメラの構図を計算した前提が崩れている)。
  撮影寸法は Invoke-RenderCheck が `--cvars` の先頭に `r.SetRes=<幅>x<高さ>`(`resolution` が無ければ 1280x720)を足して**指定する**。
  `r.SetRes` はコマンドラインで立てるとユーザー設定(`%LOCALAPPDATA%\Zen\<Project>\Settings.toml` の `[Display]`)より強い
  (窓を作る前に効き、`DisplaySettings` の大きさ・画面モードは Locked)= 開発者の表示設定で撮影寸法が変わらない(2026-10-07 まで設定を退避する必要があった)。

## 5. テクスチャストリーミングのシナリオ(`texture-streaming.json`)

| 撮影 | 条件 | 役割 |
|---|---|---|
| `full` | `r.Streaming.Enabled=0`(全 mip を求めるポリシー) | 基準 |
| `forceTop` | `r.Streaming.ForceTopMip=0`(全テクスチャに mip 0 を要求) | 条件間の整合性 |
| `streamed` | 既定(見積もり) | 見積もりで収束した見た目 |
| `coarse` | `r.Streaming.ForceTopMip=3` | 感度の保証 |
| `mipView` / `mipViewCoarse` | ビューモード 39(要る mip と常駐 mip の比較)/ それを粗い mip で | 見積もりの精度 / その負例 |

検査と 2026-09-30 の実測:
1. `exact(full, forceTop)` — 一致(差分 0)。`Enabled=0` と `ForceTopMip=0` は同じ予約テクスチャの経路で目標 mip を 0 にするので、
   これは**条件間の整合性**(目標 mip の決め方以外が揃っていること)の検証。予算を超える場面では両者は一致しなくてよい
   (`Enabled=0` は予算超過でも落とさない)。見積もりが有効な撮影(`forceTop` など)で予算により読み込みが止まると、
   目標 mip と常駐 mip が一致しないまま残るので収束の条件(§2)を満たせず上限でエラー = 失敗になる。
   `full`(`Enabled=0`)は予算を無視して全 mip を読むので、`full` 自体が予算内だったことはこの仕組みでは保証しない。
   `forceTop` が収束した(= 予算で止まらなかった)ことが、この比較が成り立つ前提の確認になる。
   mip の読み出しに失敗した場合はストリーマが警告を出し、ランナーはそれで失敗にする(目標が粗い側へ緩んで黙って収束するのを防ぐ)。
2. `differs(full, coarse)` — 17.0%(下限 5%)。
3. `similar(full, streamed)` — 差分 0。Sponza はカメラが巨大メッシュのバウンズ内で mip 0 を要求しがちな過剰側
   (VideoMemoryBudget.md §8.4)。上限(変化 1%・PSNR 40)は、見積もりの改善で少し粗くなる幅を許す。
4. `palette(mipView)` — 判定対象(不足・過剰・適正)は画面の 38%、そのうち不足 0.001%(上限 1%)・適正 21%(下限 5%)・未分類 0.06%(上限 1%)。
   赤(mip 0 でも解像度不足)はテクスチャ自体の解像度の問題で判定対象外。
5. `palette(mipViewCoarse)` — 不足 78%(下限 20%)= パレット検査が効いている負例。

既知の問題(許可した警告): PL_Sponza がソースの無い StaticMesh 2 つを参照していて、古い cooked が decode できない。
レベル側の参照の扱いはユーザー判断待ち。解消したら `allowedWarnings` から外す。

検出力の確認(2026-09-30。`-ScenarioPath` でわざと壊したシナリオ): `forceTop` を `ForceTopMip=1` にすると `exact` が失敗
(変化 7%)/ CVar 名の誤記は Entry の警告で失敗 / 存在しないプロジェクトは失敗。

## 6. GPU-based validation のシナリオ(`gpu-validation.json`)

`"gpuValidation": true` で Zen-Entry に `--gpuvalidation` を付ける。無人実行では D3D12 の ERROR が Check 失敗になるので、
撮影が失敗 = シナリオ失敗。本番の既定構成(雲・フォグ・SSR・AA 等を切らない)と VisBuffer のデバッグビュー
(テクセル密度・クラスタ LOD = 画素ごとのインスタンスを引く経路)を撮る。GBV は遅いので `captureTimeoutSec` を延ばす。
比較は「デバッグビューが実際に切り替わった」の確認だけで、本題は撮影の成否。
`rayTracingBuild`(`r.RayTracing.ConsumerGate=0`)は、RT の消費者ゲート(`RayTracing.md` §1.1。2026-10-13)で既定構成が TLAS・
シェーディング表・面の焼きを作らなくなったため、それらの経路(BLAS / TLAS のビルド・`RtSurfaceBake` のマテリアルの CS)を
従来どおり GPU-based validation に通すための撮影(絵は `lit` と同じ。比較は無い)。

2026-09-30 にこのシナリオの元になった実行で見つけて直したもの: nonuniform の付け忘れ(シャドウ選択・反射プローブ・DebugView)/
生成マテリアルが未解決テクスチャ欄の 0xFFFFFFFF を読む(MaterialDefaultTextures.md)/ 毎フレーム焼く SkyLight の IBL を
同じグラフの後続パスが UAV レイアウトのまま bindless で読む。
検出力: `SampleShadowPcf` の nonuniform を外すと ERROR 1451 で失敗することを確認(2026-09-30)。

## 6b. メッシュのページストリーミングのシナリオ(`mesh-streaming.json`)

設計 = `MeshStreaming.md`。テクスチャストリーミングは全撮影で切る(`r.Streaming.Enabled=0`)= メッシュだけの差を見る。

| 撮影 | 条件 | 役割 |
|---|---|---|
| `full` / `clustersFull` | `r.MeshStreaming.ForceAllResident=1`(全ページを常駐) | 基準(通常の絵 / クラスタの色分け = ビューモード 15) |
| `streamed` / `clustersStreamed` | 既定(GPU の要求で収束) | 本題 |
| `rootOnly` / `clustersRoot` | `r.MeshStreaming=0`(要求を出さない = 根だけ) | 感度の保証 |

検査と 2026-10-01 の実測(Sponza。ページ化されたメッシュ 29 個):
1. `exact(clustersFull, clustersStreamed)` — 差分 0。収束したストリーミングは全常駐と**同じクラスタ**を描く(要求 1 往復で目標の切り口に届く)。
2. `similar(full, streamed)` — 変化 0.005%・PSNR 57(上限 0.1%・45)。差は画面外の影の投げ手(影のビューは要求を出さない)。
3. `differs(full, rootOnly)` — 10.9%(下限 5%)/ `differs(clustersFull, clustersRoot)` — 51.6%(下限 25%)。
4. `similar(albedoLegacy, albedoMeshlet)` — 変化 7.6%・PSNR 27(上限 12%・22)。メッシュレット経路が何かを丸ごと描き落としていないことの確認
   (レガシー描画 = 代用形状と比べる)。**2026-10-01 の不具合**: ページ化の印に使ったインスタンスフラグ bit 8 が距離フェードと衝突し、
   ページ化メッシュ(カーテン・垂れ幕)がメッシュレット経路でほぼ消えた。全撮影が同じく壊れていたので 1〜3 は通っていた(当時の 3 は 0.5% / 0.24%)。

検出力の確認(2026-10-01): `streamed` / `clustersStreamed` に `r.MeshStreaming=0` を足した(= 要求の経路が壊れた)シナリオで
`exact(clustersFull, clustersStreamed)` が失敗する(変化 0.241%。カーテンが消えていた当時の値)。通常の絵の `similar` はこの壊れ方を検出しない(0.092% < 0.1%)ので、
検出はクラスタの色分けの `exact` が担う。

撮り直しの不一致(2026-10-13): `clustersFull` が間欠的に INVALID(0.015〜0.317%)になった原因は、ビューモード 15 の左上のラベル
(`DebugView.slang` の S2H。`LST` = 可視リストの先頭スロット、`SRV` / `POS` / `CLP` = そのクラスタの値)。可視リストは GPU の原子演算の順で
詰まるので先頭スロットの中身が実行ごとに変わる(差分画像は文字の部分だけ)。クラスタの色そのものは一致していた。シナリオの共通 CVar に
`r.DebugView.Label=0` を足した(§2 の「開発用の表示を消す」と同じ扱い)。

## 6c. glTF Feature Tests のシナリオ(`gltf-feature-tests.json`)

設計 = `GltfFeatureTests.md`。シナリオは生成物(`Engine/Tools/RenderCheck/GltfFeatureTests/Import-GltfFeatureTests.ps1` が書く。手で編集しない)。
Sandbox はリポジトリ管理外なので、検証機ではまずスクリプトでステージ(レベル)を作ってから回す。

## 6d. 遠景影のシナリオ(`distant-shadows.json`)

設計 = `DistantShadows.md`。レベル `PL_DistantShadows`(合成 2km 地形 + 太陽高度 10°)は生成物(`Engine/Tools/RenderCheck/DistantShadows/make_level.py`
が .r16 を式から作り、`assets create` / `terrain import-heightmap` / `level entity create` / `level set` / `cook --runtime --closure` で組む)。
Sandbox は git 管理外なので、検証機ではまずスクリプトで作る(Profile の cook ツールが無い機では `--cook-tools-config debug`)。

| 撮影 | 条件 | 役割 |
|---|---|---|
| `cam1_lit` / `cam2_lit` | 既定(`r.Shadow.Far=1`) | 谷底から丘越しに稜線の影の縁を見る / 稜線上から谷(1.2km の影)を見下ろす |
| `cam*_farOff` | `r.Shadow.Far=0` | 感度の保証(CSM 60m の外に影が無い) |
| `cam*_visualize` | `r.Shadow.Visualize=1` | 遠景の被覆画素のマゼンタ・ティントが描かれること |

検査と 2026-10-06 の実測: `differs(lit, farOff)` cam1 22.1% / cam2 51.0%(下限 10%)、`differs(lit, visualize)` 54.7% / 52.5%(下限 5%)。
全撮影 `r.AA=0`: この地形レベルは TAA 有効だと同じフレームで 2 回撮っても全画面に ±1 LSB の差(0.2%)が散る(`r.Shadow.Far=0` でも再現 =
遠景影とは無関係。`r.AA=0` で完全一致。地形ノードの非同期生成のタイミングが TAA 履歴に残る疑い・未確認)。影の検査にアンチエイリアスは要らない。

**未解決(2026-10-13 調査)**: `r.AA=0` でも `cam1_lit` の撮り直しが間欠的に一致しない(INVALID。0.001%〜0.92%)。同じ条件を 8〜16 回撮ると画像は
数個の決まった版に分かれる(版の間の差 = 空全体の ±1 の点 + 地形の遠端(2km)の 1 行で最大 24〜26/255、それ以外の地表は数画素〜数十画素の ±1)。
版の出方は 1/16〜1/2 で実行ごとに変わる。切り分けの結果(Debug、PL_DistantShadows、撮影 1 条件ごとに 8〜16 回):
- `r.Shadow=0` だけが常に一致(20/20)。`r.Shadow.Far=0` でも不一致(版の片方は `r.Shadow=0` の絵と完全に同じ)。
- 効かなかった: `r.Shadow.SDSM=0` / `r.Shadow.SDSM.Gpu=0`(絵のハッシュ自体が変わらない)・`r.Shadow.Cache=0`・`r.Shadow.Meshlet=0`・
  `r.Shadow.Meshlet.UnorderedSlots=0`・`r.VisBuffer=0`・async compute を全部切る・`r.Bloom=0`・`r.SkyLight=0`・`r.VolumetricClouds=0` /
  `r.VolumetricFog=0`(このレベルでは絵が変わらない)・撮影フレームを 200 / 400 に・settle を 120 フレームに。
- G-Buffer は一致: ビューモードの深度・法線・Unlit は 12/12 一致。SceneColorHdr(ビューモード 9)と AmbientSh(13)は割れる。
- 空の画素は遅延ライティングを通らない(`DeferredLighting.slang` は深度 0 で G-Buffer の色を返す)のに、影の有無で空の値が変わる。
  推定(未確認): 影を描くと増えるトランジェントの配置が変わり、空の LUT(SkyView / AerialPerspective はグラフのトランジェント)などが
  別のリソースとメモリを共有したときの競合・未初期化の読み。次の手 = 2 つの版で PIX キャプチャを取り、SkyViewLut / AerialPerspectiveLut /
  影の深度を比べる、または GPU-based validation 付きで回す。

## 6e. 影の受光面カリングの同値のシナリオ(`shadow-occlusion-equivalence.json`。2026-10-13)

設計 = `ShadowReceiverReprojectionGpuFit.md` §7。受光面の再投影(`r.Shadow.Meshlet.Occlusion 2` = 既定)が遮蔽なし(0)と**同じ影**を描くこと。
レベル `PL_ShadowReceivers`(と体積霧の測定用 `PL_ShadowReceiversFog`)は生成物(`Engine/Tools/RenderCheck/ShadowReceivers/make_level.py` が
1m 角のクアッドの glTF を合成して取り込み、海・立てた半透明のガラス(`M_MatBlend` = gltf-feature-tests の資産)・画面外の上空の小板の
キャスター・不透明の桟橋を置いて cook する)。キャスターは**画面の外**なので、深度にある受光面だけで判定すると「受光面ゼロ」で消え、
水面とガラスの影が欠ける = 印が効いていることの負例が作れる。キャスターは 0.6m 角の小板(大きい板は `MinHzbTexels 32` の粗い mip の
保守化で判定されず、印が無くても消えない)。

| 撮影 | 条件 | 役割 |
|---|---|---|
| `sponzaOcc0` / `sponzaOcc2` / `sponzaOcc2FineHzb` | Sponza。Occlusion 0 / 2 / 2 + `MinHzbTexels=1` | 不透明だけの場面の同値(GPU フィット SDSM)。FineHzb = 細かい mip まで判定させて厳しく見る |
| `sponzaCpuFitOcc0` / `sponzaCpuFitOcc2` | `r.Shadow.SDSM.Gpu=0` | CPU フィットの経路 |
| `sponzaNoShadow` | `r.Shadow=0` | 感度の保証(Sponza の絵に影が効いている) |
| `receiversOcc0` / `receiversOcc2` / `receiversOcc2FineHzb` / `receiversCpuFitOcc0` / `receiversCpuFitOcc2` | PL_ShadowReceivers | 深度に無い受光面(海の水面・ガラス)の同値 |
| `receiversAsyncOcc0` / `receiversAsyncOcc2` | `r.VisBuffer.ResolveAsync=0` + `r.Shadow.Meshlet.Async=1` | 影のカリングを async compute で回す構成(既定の ResolveAsync 1 では影はグラフィックス)。印 → 散布のキュー間の待ちを通す |
| `receiversUnmarked` | `ForwardReceivers=0` | 負例: 印を止めると水面とガラスの影が消える |
| `glassOcc0` / `glassOcc2` / `glassUnmarked` | `r.Ocean=0` | 半透明のガラスだけ(packet のラスタ単独)の同値と負例 |
| `sponzaOcc2Slices` / `receiversOcc2Slices` | `ReceiverSlices=1` | 受光面をスライス k と k + 1 にだけ印す(2026-11-03 から既定)の同値 |
| `bandOcc0` / `bandOcc2Slices` / `bandOcc2AllCascades` / `bandSliceOnly` | PL_ShadowCascadeBand(太陽の影の距離 300m)。`ReceiverSlices` 1 / 0 / 2 | カスケードの境目の帯だけに落ちる影の同値と、k + 1 を外した負例(下) |

検査と 2026-10-13 の実測(1 回目): exact はすべて差分 0。`differs(sponzaOcc0, sponzaNoShadow)` 48.7%、`differs(receiversOcc0, receiversUnmarked)`
2.5%(下限 0.5%)、`differs(glassOcc0, glassUnmarked)` 1.1%(下限 0.2%)。
検出力: 負例の 2 つ(印を止める)がそのまま「印が壊れたとき」の検出(exact が落ち、differs が通る)。

**カスケードの境目の帯(2026-11-03。`ShadowReceiverReprojectionGpuFit.md` §9)**: レベル `PL_ShadowCascadeBand` は生成物
(`Engine/Tools/RenderCheck/CascadeBand/make_level.py`。平面メッシュは PL_ShadowReceivers と共有)。地面 1km と、画面の外(高さ 40)の横長の板 35 枚で、
影の列を視点から 6〜280m に幾何級数で並べる。帯(スライス末尾 20%)の画素はディザで次のカスケード k + 1 を引くので、受光面を k だけに印す
(`ReceiverSlices=2` = 検査用の負例)と帯の影が欠ける: `differs(bandOcc0, bandSliceOnly)` 実測 67 画素(0.0073%)・最大差 48(下限 0.003%)。
レベルの太陽の影の距離(`DirectionalLightComponent._shadowDistance`)を 300m にしてある: 既定 60m では帯の幅が 1〜3m で、受光面の判定の足跡(受光面の HZB = 影の解像度の 1/8 + 広げ)が次のスライスに届き、
k だけにしても画が変わらなかった(Sponza・PL_ShadowReceivers でも k + 1 を外して落ちなかった = §78.4)。
cook は今の CLI で行うこと(古い zen.dll で cook すると共有のマテリアル SR_Grey が古い形式で書き直され、ランタイムが decode できない警告が出る)。

## 6f. SDR 出力のディザと 10 bit のシナリオ(`output-dither.json`。2026-11-05)

HdrOutput.md §11(10 bit のバックバッファ)/ §12(出力のディザ)の本番の経路(TakeScreenShot = バックバッファを読み戻す)を Sponza で撮る。
撮影: `ditherOff`(`r.Output.Dither=0`)/ `ditherOn`(既定)/ `animated`(`r.Output.Dither.Animate=1`)/ `tenBitOff` / `tenBitOn`(`r.Output.SdrBits=10`)。

| 比較 | 何を確かめるか | 2026-11-05 実測 |
|---|---|---|
| `differs(ditherOff, ditherOn)` 0.05 以上 | ディザが掛かっている(感度の保証) | 29.463% |
| `similar(ditherOff, ditherOn)` threshold 1 | ディザは ±1 段だけ動かす | 変化 0%・最大差 1 |
| `differs(ditherOn, animated)` 0.05 以上 | 模様のずらしがフレーム番号で効く(各撮影の 2 回撮りが同じフレームで同じ画を確かめる) | 34.584%・最大差 2 |
| `similar(ditherOff, tenBitOff)` threshold 1 | 10 bit の撮影(ConvertRgb10A2ToBgra8)は 8 bit と同じ色 | 変化 0%・最大差 1 |
| `similar(ditherOn, tenBitOn)` threshold 2 | 10 bit のディザ(±1/1023)を 8 bit へ落とした値と 8 bit のディザ(±1/255)の差 | 変化 0%・最大差 2 |

`maxChangedRatio` 0.002 = Sponza の撮影ごとの状態の揺れ(§2.1。0.04〜0.10%)の分。揺れた回は 2 回撮りの不一致で INVALID になる
(2026-11-05 の全体の回で `animated` が 0.032% の不一致。単独で 2 回回して 2 回とも PASS)。
帯が消えることそのものは Sponza では測れない(なめらかな暗いグラデーションが無い)= `OutputDitherGpuTest.RampLosesBandsWithinOneStep` が見る。

## 6g. フレームパケットを遅らせて消費する検証モードのシナリオ(`frame-packet-defer.json`。2026-11-15)

`r.FramePacket.DeferConsume 1`(RenderThread_WorldPartition_FastGeo_Review.md §7-5 の段 3)は、公開したフレームパケットを次の tick の sim の後に
消費する。描画がパケットと描画側の状態だけを読んでいれば、表示が 1 フレーム遅れるだけで絵は変わらない。**動かない場面**
(glTF のテスト用ステージ)で比べる = 1 フレームの遅れが絵に出ない(Sponza は水面が時間で動くので使えない)。

| 検査 | 確かめること | 2026-11-15 の実測 |
|---|---|---|
| `exact(game, gameDeferred)` | 視点・設定・シーンの変更がパケットだけで渡っている | 差分 0 |
| `exact(gameUnlit, gameUnlitDeferred)` | view の設定(表示モード)もパケットで渡っている | 差分 0 |
| `differs(game, gameUnlit)` 0.05 以上 | 比べている絵が設定の違いに反応する(感度の保証) | 99.662% |
| `exact(lamp, lampDeferred)` | ライト(所有 packet で渡る保持型シーンの変更)が同じ | 差分 0 |

**sim と描画を重ねるモード**(`r.FramePacket.Overlap 1`。同 §7-5 の段 7。2026-11-16 に足した撮影): 描画を別のスレッドで次の tick の sim と
並行に走らせても、同じ絵が出る。撮影の成否(assert・RHI の持ち主の契約違反が無いこと)も本題。

| 検査 | 確かめること | 2026-11-16 の実測 |
|---|---|---|
| `exact(game, gameOverlapped)` | 重ねても絵が変わらない | 差分 0 |
| `exact(gameUnlit, gameUnlitOverlapped)` | view の設定も同じ | 差分 0 |
| `exact(lamp, lampOverlapped)` | ライトの変更も同じ | 差分 0 |

見ていないもの: 動く場面・Play・レベルの切り替え・viewport の生成と破棄(§7-5 の「まだ確かめていないこと」)。

## 7. 採らないもの

- **他エンジンの出力を正解にする比較**: トーンマップ・露出・シェーディングモデル・時間方向の処理が違うので画素は必ずずれ、
  合否にならない。見た目合わせの参考(人が並べて見る)に留める。
- **GoogleTest の中で実アセットを組み立てる**: アセットの読み込み・マテリアル結線は RenderIntegration 層にあり、
  テストで同じ経路を組み直すと本番と別の経路を確かめることになる。

## 8. 今後

入口・結果の形・比較・基準の承認の一本化は `TestHub.md`(2026-10-02 設計)。RenderCheck は廃止せず、そのうち `render` 種のランナーになる
(ランナーの C# 化・シーンのカメラからの撮影・`golden` 検査・決定性の組は `TestHub.md` §8)。下の項目のうち Golden と決定性の組はそちらで扱う。

- 承認済み Golden 画像の検査(`golden` 型)。更新は明示の指定かつ人の承認(差分画像を添える)。AI が Golden を撮り直して
  テストを通すことはしない(AGENTS.md)。
- 性能の予算(GPU 時間・VRAM)を同じシナリオで測る(交互に回して中央値)。
- 決定性の条件をコマンドライン 1 個にまとめるかは、シナリオが増えてから決める。
