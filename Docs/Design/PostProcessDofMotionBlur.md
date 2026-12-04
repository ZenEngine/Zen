# 被写界深度(DOF)とモーションブラー

真実はこの文書。実装は `Engine/Shaders/Private/Passes/DepthOfField.slang` / `MotionBlur.slang` と
`Engine/Sources/Renderer/Private/Post/DepthOfFieldPass.*` / `MotionBlurPass.*`。

## 参照

- Jorge Jimenez, **"Next Generation Post Processing in Call of Duty: Advanced Warfare"**, SIGGRAPH 2014 Advances in Real-Time Rendering.
  https://www.iryoku.com/next-generation-post-processing-in-call-of-duty-advanced-warfare/ (コース: https://advances.realtimerendering.com/s2014/)
  → 半解像度 scatter-as-gather DOF、タイル化モーションブラー、interleaved gradient noise。
- Guillaume Abadie, **"A Life of a Bokeh"**, SIGGRAPH 2018 Advances in Real-Time Rendering.
  https://advances.realtimerendering.com/s2018/index.htm (UE のドキュメント: https://dev.epicgames.com/documentation/unreal-engine/cinematic-depth-of-field-in-unreal-engine)
  → 物理カメラ CoC、near/far 分離と被覆(alpha)、CoC 重み付き縮小でのハロー抑制。
- Morgan McGuire, Padraic Hennessy, Michael Bukowski, Brian Osman, **"A Reconstruction Filter for Plausible Motion Blur"**, I3D 2012.
  https://casual-effects.com/research/McGuire2012Blur/McGuire12Blur.pdf (ACM: https://dl.acm.org/doi/10.1145/2159616.2159639)
  → TileMax / NeighborMax / 深度と速度で前景・背景を分類する再構成フィルタ。

## パイプライン上の位置

```
TAA → (SSR 色履歴 capture) → DOF → モーションブラー → (分離半透明の合成) → Bloom のピラミッド → 自動露出(計測は Bloom を含まないシーンカラー) → トーンマップ(Bloom の合成はここ)
```

- **分離半透明の合成**(2026-11-05。`SeparateTranslucencyProduct`、`TranslucencyPass.md` §10): マテリアルの Composite After DOF が立った
  半透明は別の層(rgb = premultiplied 色 / a = 透過率)へ unjittered で描かれ、ここで `scene × a + rgb` で重ねる。DOF / MB の**後**なので
  背景の深度・速度でボケたり流れたりしない(粒・火花向け)。Bloom の**前**なので発光する粒はにじむ(`r.Bloom.Async` のピラミッドは
  DOF 前の HDR から積むため、async 時は層の輝点はブルームに乗らない)。層は TAA を受けない(ジッタ無しで描く)。
- **Velocity は G-Buffer 直後に作られる**(2026-11-05。Velocity ノードが AfterGBuffer+20 へ移動): モーションブラーが有効なら
  TAA Off / FXAA でも Velocity ノードが作る(`VelocityNode::IsWanted`)。PostProcess の作り直しは Velocity ノード不在の Recipe 向けの保険。

- **自動露出 / ローカル露出の計測は Bloom 合成前の色**(2026-11-05。`PreBloomSceneColorProduct`): ブルームは輝点の周辺に偏って
  乗るので、合成後を測ると露出がブルーム量に、ブルーム量が露出に依存するフィードバックになり適応が揺れる。ノードの並びは変えず、
  PostProcess が Bloom 直前のハンドルを成果として渡す。
- **Bloom の合成はトーンマップのパス**(2026-12-03): 専用の合成パス(`BloomComposite`)とフル解像度の HDR 1 枚をやめ、トーンマップが
  シーンを読むときに `lerp(scene, bloom, strength)` で混ぜる(`FrameBloom`。色収差が有効ならシーンと同じ点から読む)。シーンカラーは
  常に Bloom を含まないので、上の「Bloom 直前のハンドル」は不要になった(測光はシーンカラーをそのまま読む)。外部アップスケーラと
  バッファ可視化(HDR シーンカラー等)が読む色も Bloom を含まない。

- **TAA 後**: 線形 HDR でテンポラルに安定した画像へ掛ける(ボケ/流れの中でジッタが暴れない)。
- **SSR capture 後**: 翌フレームの反射ソースはボケていない画像(反射がボケるのはレンズではなく水面の粗さ)。
- **Bloom 前**: ボケた輝点にブルームが乗るのが正しい(実カメラの順序: レンズ → センサー)。
- 正射影とパストレーサでは積まない。

## DOF

### CoC(全解像度 px、符号付き。負 = 手前)

薄レンズ: 絞り直径 `A = f/N`、`CoC(mm) = A·f·|d−S| / (d·(S−f))`。センサー幅 `w_s` と画面幅 `W` で
`CoC(px) = CoC(mm) / w_s · W`。C++ は `scale = (f²/N)/(S−f) · W/w_s` を渡し、シェーダは
`coc = scale · (d−S)/d` を `±maxCocPixels` でクランプする(`DepthOfFieldPass::ComputeCocScalePixels`)。
設定は `RenderViewSettings::depthOfField`(focusDistance/fStop/focalLengthMm/sensorWidthMm/maxCocPixels)。

### パス

| # | エントリ | 解像度 | 内容 |
|---|---|---|---|
| 1 | `CsDofSetup` | 半 | 2×2 縮小。CoC は |CoC| 最大を採用、色は「採用 CoC との近さ」で重み付け(前景と背景の混色 = ハロー抑制)。半解像度 px の CoC を R16F へ |
| 2 | `CsDofTileMax` | 8×8 タイル | (最大 near, 最大 far)。wave 縮約 + groupshared |
| 3 | `CsDofTileDilate` | タイル | 3×3 膨張。near の散乱半径をタイルへ広げる(scatter を gather で近似する要) |
| 4 | `CsDofGather` | 半 | 3 リング 48 タップ。far は自 CoC を半径に「サンプル CoC ≥ 距離」で重み(手前の鮮明な物体は背景へ滲まない)。near はタイルの最大 near CoC を半径に同様に集め、被覆率(alpha)を出す。カーネルは**絞り多角形**(bladeCount)に沿わせ、**口径食**(vignetteStrength。画面中心からのオフセット円で切る = 猫目)の外は捨てる。IGN はフレームで位相を回す |
| 5 | `VsDofScatter` / `PsDofScatter` | 半 | **輝点 scatter**(ハイブリッド)。Setup で輝度 > scatterThreshold の半解像度画素は閾値分だけ gather に残し、残差を raw バッファへ append(InterlockedAdd)。間接 draw(`DrawIndirect`)でスプライト(半径 = \|CoC\|)を描き、PS でボケ形状(多角形 ∧ 口径食)の内側に `残差 / 面積` を加算。far/near の 2 枚(RGBA16F・加算ブレンド)。上限 16384 個 |
| 6 | `CsDofTemporal` | 半 | far/near 層の時間蓄積。prevUv = velocity か depth+prevViewProj のカメラ再投影。3×3 AABB クランプ、`lerp(cur, hist, temporalBlend)`。履歴は ViewState::dofFarHistory / dofNearHistory |
| 7 | `CsDofComposite` | 全 | sharp → far + scatterFar(自 CoC でブレンド)→ near(被覆で上書き)+ scatterNear。**slight out of focus**(\|CoC\| < 6px)は全解像度の小 gather(2 リング 24 タップ、CoC 重み)で作り、4..6px で半解像度層へ移行 = 合焦付近に半解像度の階段を出さない。デバッグ表示 = CoC(R=near G=far) |

`CsDofScatterClear`(1 スレッド)が毎フレーム間接引数 {6, 0, 0, 0} を初期化する。

### 薄い物体レイヤー(髪の契約)

`DepthOfFieldInputs::thinLayer`(RG16F = 被覆率, reverse-Z 深度。任意)。髪などの被覆合成される薄い物体は
深度バッファへ自分の深度を書けない(書けば背景が消える/書かなければ背景の CoC で扱われる)ので、
別レイヤーに自分の深度と被覆率を持ち、DOF は `coc = lerp(coc(depth), coc(thinDepth), coverage)` で
CoC を決める。Setup と Composite の両方で参照する。今は誰も書いていない(`FrameContext::thinLayer` 無効)が、
ストランド髪の実装時にこの入力へ書けばよい。UE の「髪で DOF が壊れる」の原因は、髪が深度を持たない
(または半透明として DOF から外れる)ことなので、契約を最初から用意しておく。

## モーションブラー

### 速度

`velocity`(RG16F、UV 差 `cur − prev`。動的メッシュ/水面/スキンが書く。0 = 静的)を全画素で px へ。
0 の画素は `depth + prevViewProj` のカメラ再投影で埋める(TAA と同じ unjittered 規約) = カメラが動けば
背景も流れる。`× shutterFraction`(0.5 = 180° シャッター)で「露光中に動いた距離」にし、`maxRadiusPixels`
で長さをクランプ、0.5px 未満は 0(ジッタ残差を流さない)。RGBA16F に (vx, vy, depth) を同居させる。

### パス

| # | エントリ | 内容 |
|---|---|---|
| 1 | `CsMbVelocitySetup` | 上記 |
| 2 | `CsMbTileMax` | 20×20 タイルで長さ最大のベクトル(方向を保つ) |
| 3 | `CsMbNeighborMax` | 3×3。隣タイルは自タイルへ向いている速度のみ採用 |
| 4 | `CsMbReconstruct` | NeighborMax 方向へ N サンプル(既定 16・ジッタ・自画素方向と交互)。前景/背景を soft depth compare で分類し、`b·cone(d,|v_s|) + f·cone(d,|v_c|) + cylinder·cylinder·2` を重みに(McGuire 2012 式 (4))。サンプルの速度方向が進行方向と直交なら寄与を落とす |

タイル幅 ≥ 最大半径が NeighborMax の前提(C++ が `maxRadiusPixels ≤ 20` にクランプ)。

### 髪

薄い物体は velocity バッファへ自分の速度を書けば(被覆合成込み)そのまま流れる。深度が無くても
「velocity がある」ことで動く物体として分類され、深度 1 個/画素の前提と衝突しない。

## 設定と CVar

- 値の真実は `DepthOfFieldParams` / `MotionBlurParams`(PostProcessRegistry.md。Volume / カメラの Effect が Override 付きで主張し、同期点で解決)。
  **ON/OFF は無い**: 強度 `amount`(中立値 0 = 積まない。DOF は CoC の倍率、MB は速度の倍率。2026-09-22 に `enabled` を廃止)。
  `DepthOfFieldEffect` / `MotionBlurEffect` の既定は `amount = 1`(付けたら効く)。
- `DepthOfFieldParams`: amount/focusDistance/fStop/focalLengthMm/sensorWidthMm/maxCocPixels/bladeCount(6)/bladeRotation/vignetteStrength(0.4)/
  scatterThreshold(4.0 線形 HDR)/temporalBlend(0.7)。
- `r.DOF` 0/1/2、`r.DOF.FocusDistance`、`r.DOF.FStop`、`r.DOF.FocalLength`、`r.DOF.Scatter` / `r.MotionBlur` 0/1/2、`r.MotionBlur.Shutter`:
  すべて `ApplyDevelopmentPostProcessOverrides`(同期点)が解決結果へ畳む(0 = amount 0 / 2 = amount 1 + CVar の値。デバッグ/検証用)。
  ノードは per-view のショーフラグと `IsActive()` だけを見る。`r.DOF.DebugView` / `r.DOF.Temporal` / `r.MotionBlur.DebugView` はパスの実行 knob(ノード側)。

## テスト

`Zen-RendererTests.exe --gtest_filter=PostProcessPassTest.*`
- DOF: 白黒の縦エッジ。合焦深度では入力一致(バイパス)、合焦外ではエッジが広がり、行の総和(エネルギー)が保存。
- MB: 細い縦線 + 一様速度 16px。静止時は入力一致、移動時は線が薄まり両側へ滲み、半径外は不変、エネルギー保存。

### Abadie 2018 との対応

| 要素 | Abadie 2018 | Zen |
|---|---|---|
| 物理カメラ CoC | ○ | ○ |
| near/far 分離 + タイル | ○ | ○ |
| 輝点 scatter(ハイブリッド) | ○ | ○(残差スプライト・間接 draw) |
| ボケ形状(羽根・口径食) | ○ | ○(正多角形 + オフセット円。羽根の曲率は未) |
| タイル分類で負荷制御 | ○ | ×(全タイル同じ経路。gather は半径 ≤ 0.5 で早期終了のみ) |
| テンポラル安定化 | ○ | ○(far/near 層の蓄積 + IGN 位相回し) |
| フル解像度再結合 | ○ | ○(slight out of focus の全解像度小 gather) |

## 未対応 / 既知

- タイル分類(fast/slow gather の切替)は未。負荷は全画面一定。
- 絞り羽根の曲率(丸みのある多角形)・収差(色ずれ・輝度縁)は未。
- scatter の口径食は形状のみで、面積の正規化は口径食で欠ける分を無視する(画面端で僅かに明るい)。
- 半透明(海面含む)は不透明深度で CoC が決まる(海面は自分の深度を書くので正しい。パーティクルは背景の深度)。
- モーションブラーは 1 フレーム前との差 = 可変フレームレート時に長さが変わる(時間正規化は未)。
- 実機目視は未。GPU コスト未計測(1080p 目安: DOF ≈ 0.6ms、MB ≈ 0.4ms)。
