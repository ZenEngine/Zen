# TAA の改善(既定の軽い TAA)と、テンポラルアップスケーラの共通の入口

状態: **提案(2026-10-11)**。実装の現在地は末尾の「実装状況」。

## 1. 目的と範囲

- 目的: どの GPU でも動く**既定の TAA を、軽いまま(1080p で 0.3〜0.5 ms 程度を目安。合否の値にはしない)見た目を一段上げる**。
  残像(隠れていた所が見えてくる場所・動く物の後ろ)・静止時のぼけ・ちらつきを減らす。
- 参考: AMD FidelityFX SDK v1.1.4 の FSR 3.1 アップスケーラ(MIT)。**移植ではなく、必要な部品だけ取り込む**。取り込んだ範囲は
  `// @thirdparty Begin - FidelityFX SDK` 〜 `End` で囲み、同じフォルダに `FidelityFX SDK.tps` を置く(AGENTS.md §7)。
- 将来: DLSS / XeSS / FSR(と、ゲーム機ごとの方式)を**同じ入口**から差せるようにする。今回は入口の型と、既存の XeSS プラグインの
  移し替えまで。DLSS 本体・FSR 4・フレーム生成・自前の超解像(TAAU)は範囲外(§9)。

## 2. 現状(確認済み)

| 項目 | 実装 | 根拠 |
|---|---|---|
| TAA | compute 1 パス・内部解像度。3×3 closest-depth dilation → velocity / カメラ再投影 → Catmull-Rom 9 タップ → YCoCg 分散クリップ(γ=1)→ 輝度重み付き固定ブレンド 0.9 | `Passes/TaaResolve.slang`、`Post/TaaPass.cpp`、`Pipeline/Nodes/TaaNode.cpp` |
| 履歴 | RGBA16F 1 枚(`ViewportHistory::taaHistory`)。view の epoch(カメラカット)で自動的に無効 | `RenderView::HistoryKey`、`HistoryTexture` |
| ジッタ | Halton(2,3) 8 位相。NDC で `+2px/W`・`+2py/H`(画面 = y 下向きでは `(+px, −py)` ピクセルずれる) | `ViewportRenderer.cpp:104-135`、`TaaNode::ResolveTemporalSetup` |
| velocity | RG16F・UV 空間・`prevUv = uv − velocity`。動く物だけ書く(静止画素は 0 = カメラ再投影)。スキン(前フレームのスキン済み VB)・植生の風を含む。半透明・粒は書かない | `MeshletVelocity.slang`、`MeshletScene.cpp:86`、`HairComposite.slang`、`OceanForward.slang` |
| 前フレームの変換 | `MeshInstance::prevTransform` = 前の描画フレームに描いた transform。描画フレーム末の `MeshFeature::EndFrame` が追従させる。追従させるのは前回の EndFrame から `SetTransform` で transform が変わったインスタンスだけ(SetTransform が重複を除いて列に積む。2026-10-13〜)。transform の書き手は `AcquireMesh`(prev も同じ値で始まる)と `SetTransform` だけなので、**EndFrame の後は全インスタンスで prev == transform**(全件を写していたときと同じ)。解放後に列に残ったハンドルは版が違うので飛ばす | `MeshFeature.cpp` の `SetTransform` / `EndFrame`、RendererTests `MeshFeatureEndFrameTest`(全件を写す模型との乱数突き合わせ) |
| 露出 | TAA は Exposure ノード(AfterPostProcess 50)より前。前フレームの確定値は `ResolveViewExposure(gViewParams)` で読める | `ZnShaders/Scene/PerView.slang` |
| 外部アップスケーラ | XeSS プラグイン(`r.AA 3`)。密なモーションベクトル(`UpscalerVelocity`)を作って渡す | `Docs/Design/RenderPipeline.md` §7 |
| 品質の検査 | TAA の品質を測るテストは無い | `RendererTests` を grep |

## 3. FSR 3.1 から取るもの・取らないもの

FSR 3.1 の GPU 側(`sdk/include/FidelityFX/gpu/fsr3upscaler/`)は 8 パス。既定の TAA には次だけを取る。

| 部品 | 取る | 理由 / 出典 |
|---|---|---|
| 3×3 の最も手前の深度での MV の dilation | ○ | 物の縁の残像。`prepare_inputs.h:59-125` |
| **前フレームの最も手前の深度の再構成**(現フレームの深度を前フレームの位置へ `InterlockedMax` で散らす)と、それによる**ディスオクルージョンの検出** | ○ | 残像の主因。前フレームの深度バッファが要らない。`prepare_inputs.h:23-50`、`prepare_reactivity.h:23-69` |
| 蓄積カウンタ(0 → ⅓ → ⅔ → 1。ディスオクルージョン・リアクティブで 0 に戻す)と、動きで履歴の重みを 0.15 まで下げる式 | ○ | 動きの多い所のぼけと、隠れていた所の残像。`prepare_reactivity.h:204-238`、`accumulate.h:95-102` |
| 現フレームの 3×3 をジッタの位置を考えた Lanczos-2(近似)で再構成し、3×3 の最小・最大で dering。新しい画素はガウスの 3×3 平均 | ○ | 静止時の解像感と、新しい画素のギザギザ。`upsample.h:23-80, 301-644`、`sample.h:158-196` |
| 楕円体のクリップ(YCoCg・露出を掛けた線形・輝度軸 1.7 倍・箱の大きさ 1〜3σ を動き・蓄積・リアクティブで変える) | ○ | 履歴の整流。`accumulate.h:44-70`、`common.h:149-182` |
| 可逆トーンマップ(最大チャンネルの Reinhard)の空間でのブレンド | ○ | HDR の明るい点のちらつき。`common.h:245-253` |
| RCAS(シャープン。ノイズ抑制あり) | ○(別パス・任意) | TAA のぼけの補正。`ffx_fsr1.h:653-773` |
| 履歴の 4×4 Lanczos-2 | ×(Zen の Catmull-Rom 9 タップ + 2×2 の dering で代用) | コスト |
| 輝度の不安定さ(A-B-A のちらつき)・細い物のロック | △ 第 2 段 | 効果は大きいが、4 フレームの輝度履歴など費用と複雑さが増える。測ってから決める |
| シェーディングの変化の検出(ピラミッド 2 回)・自動露出 | × | 一番重い。リアクティブマスクで代える。露出はエンジンの値を使う |
| 自動リアクティブ(不透明だけの色との差) | △ 第 2 段 | 半透明の前の色の写しが要る |
| 超解像の部分(カーネルの幅の適応・表示解像度の MV・ロックの高解像度配置) | × | 等倍では効かない。TAAU は §9 |

## 4. パス構成(内部解像度・等倍)

```
[TaaClear]    再構成深度(R32_UINT)を 0(= reverse-Z の最遠)で埋める
[TaaPrepare]  3×3 nearest depth → 密な MV(その座標で velocity か カメラ再投影)→ DilatedMotion(RG16F・UV 差分 prev − cur)
              DilatedDepth(RG32F: 最も手前のデバイス深度 / 最も奥の距離 m)。最も手前の深度を前フレームの位置の bilinear 4 テクセル
              (重み > 0.01 のもの)へ InterlockedMax(asuint(depth))。**小さな動き(4K 換算 0.25〜0.75 px 未満)は 0 に丸めて自分の位置へ
              散らす**(書き込みは省かない。静止した手前の物が遮蔽の材料として残る)。読む側(Resolve)も同じ閾値で丸める
[TaaResolve]  ディスオクルージョン(再構成深度を 4 タップ)・蓄積カウンタ・現フレームの再構成・履歴(Catmull-Rom + dering)・
              楕円体クリップ・可逆トーンマップ空間のブレンド → 履歴の色(RGBA16F・a = シーンの a)と蓄積(R8)
[TaaSharpen]  RCAS(r.TAA.Sharpness > 0 のときだけ。履歴は汚さず別のテクスチャへ書く)
```

- 履歴は 2 本(色 RGBA16F・蓄積 R8_Unorm)。どちらも `ViewportHistory` が持ち、同じ key で import する。**どちらか一方でも無効
  (初回・リサイズ・epoch・フレーム飛び。HistoryTexture の判定)なら両方とも読まない**(リセット = 新しい画素の扱い)。
- 色の履歴は「露出を掛けない線形」で持ち、使うときに前フレームの露出を掛ける(露出の変化で履歴が飛ばない)。
- 深度の比較は**カメラからの前向きの距離(正の値・m)**で行う: 投影行列の z・w 行から `distance = |(B − d·D) / (d·C − A)|`
  (view 空間の z は負なので絶対値を取る。透視・正射影の両方で正しい。係数は C++ が渡す)。無限遠(reverse-Z の d = 0)は 65504。
- ジッタ: 画面のずれ(ピクセル・y 下向き)= `(jitter.x · W/2, −jitter.y · H/2)`。タップの位置 = `tapOffset − ずれ`。

## 5. 主要な式と定数(既定値。`TaaSettings` に持ち、計測で調整する)

- ディスオクルージョン: 4 タップの有効なもの全部で `zCur − zPrev > 0` のとき、`sep = 1.37e-5 · |size/2| · max(zCur, zPrev)`、
  `disocc = 1 − Σ saturate(sep / (zCur − zPrev))·w / Σw`(FSR と同じ)。
- 蓄積: `acc = 履歴の蓄積(bilinear)`(画面外・履歴なし = 0)→ `acc *= (1 − reactive)·(1 − disocc)` → 新しい画素 = `acc < 0.01`。
  保存は `saturate(acc + 1/3)`。
- 速度: `v4k = |mv · (3840, 2160)|`(FSR と同じ「4K 換算のピクセル」)。履歴の重み `base = min(acc, lerp(acc, 0.15, saturate(v4k / 0.5)))`。
- 現フレームの重み `upW = Σw_lanczos · 0.74/16`、`alpha = upW / (base + upW)`(静止で約 1/23、動きで約 1/4)。
- クリップの箱: `T = max(saturate(v4k/20), 1 − acc, √reactive)`、`scale = lerp(3, 1, T)`、半径 = σ · (1.7, 1, 1) · scale。
- RCAS: FSR 1 の式(ノイズ抑制あり)。`sharp = exp2(−(2 − 2·sharpness))`。HDR は可逆トーンマップで挟む。

## 6. 共通の入口(DLSS / XeSS / FSR 等のプラグイン用)

- `ZnRenderer/Upscale/TemporalUpscalerInputs.h`(公開): 入力の束 `TemporalUpscalerInputs` と、履歴のリセット判定 `TemporalUpscalerHistory`、
  束を作る `MakeTemporalUpscalerInputs(ctx, device, history, 色, 深度, velocity, リアクティブ)`。**単位と向きは型の契約**(色 = 内部解像度の
  線形・露出なし / 深度 = reverse-Z / velocity = エンジンの規約 / ジッタ = 内部解像度ピクセル・y 下向きの描画内容のずれ)。
  欄: 解像度(内部・出力)・ジッタ・リセット・正射影か・near・垂直 FOV・前フレームの確定露出(状態バッファの SRV + 1 / 手動露出)。
  テクスチャの成果は呼び出し側が自分の宣言どおりに読んで渡す(関数は成果を読まない = 宣言違反を作らない)。
- リセット条件は HistoryTexture と同じ(初回 / view の切り替え / フレーム飛び / 内部解像度の変化 / 履歴世代の変化)。SDK の初期化し直しの後は
  `TemporalUpscalerHistory::Invalidate()`。
- 全画素のピクセル単位 MV が要る SDK は既存の `UpscalerVelocityPass`(view 定数の行列で静止画素を埋める)を使う。
- XeSS プラグインはこの入口へ移した(リセット判定とジッタの変換を共通化)。DLSS / FSR のプラグインは同じ束から SDK の規約へ写す
  (FSR の near / far / FOV / 露出もこの束の欄から作れる)。
- ジッタの位相の数は既存の `TemporalJitterPhaseCount(renderScale)`(8 / 倍率²。等倍で 8)を使う。
- mip バイアスの式 `log2(render/output) − 1` は関数だけ用意し、今回は**適用しない**(全マテリアルの見た目が変わるため、TAAU と一緒に入れる)。
- リアクティブマスク: 成果 `TemporalReactiveMaskProduct`(R8・内部解像度・任意)。今回は**読む側だけ**作る(書き手 = 半透明・粒・水は第 2 段)。

## 7. 設定

- `r.TAA.Method`: 0 = 従来の resolve、1 = 新しい resolve(既定)。比較の期間だけ残す(評価が済んだら 0 を消す)。
- `r.TAA.Sharpness`: 0..1(既定 0.25)。0 でシャープンのパスを積まない。

## 8. 検証

- `RendererTests` の `TemporalAntiAliasing.*`(パス単体・合成入力 128²):
  1. 一様な画像はジッタと蓄積を経ても変わらない(誤差 < 1e-3)。NaN / Inf が出ない(1e4 の明るい点を含む)。
  2. 静止した斜めの縁: 32 フレーム後の出力が面積のカバー率(解析値)に近く、AA なしより誤差が十分小さい。縁の位置がずれない(ジッタの符号の検査)。
  3. ディスオクルージョン: 遠い暗い背景の手前を明るい四角が動く。四角が去った画素が背景の値へ戻る(残像の ROI)。
  4. リアクティブ = 1 の画素は履歴に依存しない(違う履歴から同じ入力 → 同じ出力)。
  5. RCAS: sharpness 0 で恒等、一様な画像で不変。
  - 壊して落ちることを確かめる: ディスオクルージョンを外す → 3 が落ちる / ジッタの符号を反転 → 2 が落ちる。
- 計測(`DISABLED_TemporalAntiAliasingPerformance`。`CreateBenchDevice`): 1920×1080 で従来 / 新 / 新 + RCAS の GPU 時間を交互に測る。
- 描画を変えるので `.\Verify.ps1 -SkipTests -RenderChecks`(TAA を使うシナリオは `gpu-validation` など。しきい値は緩めない)。

## 9. 範囲外・第 2 段

輝度の不安定さとロック / 自動リアクティブとリアクティブマスクの書き手 / 自前の TAAU(出力解像度での再構成・カーネル幅の適応・mip バイアス・
出力解像度でのポスト)/ DLSS・FSR のプラグイン / シェーディングの変化の検出。

## 実装状況(2026-10-11)

| 済 | 内容 | 実体 |
|---|---|---|
| ✓ | 4 パス(Clear / Prepare / Resolve / Sharpen)。`r.TAA.Method`(既定 1)・`r.TAA.Sharpness`(既定 0.25) | `Passes/TemporalAntiAliasing.slang`、`ZnShaders/PostProcess/TemporalAntiAliasing.slang`(FSR 由来の式。`@thirdparty` + `FidelityFX-SDK.tps`)、`Post/TemporalAntiAliasingPass.*`、`Pipeline/Nodes/TaaNode.cpp` |
| ✓ | 履歴 2 本(`ViewportHistory::taaHistory` / `taaAccumulationHistory`) | `ViewportHistory.*` |
| ✓ | 共通の入口と XeSS の移し替え | `ZnRenderer/Upscale/TemporalUpscalerInputs.h`、`Private/Upscale/TemporalUpscalerInputs.cpp`、`Plugins/XeSS/.../XessUpscalerNode.*` |
| ✓ | 共有の関数: `PreviousUvFromCameraMotion`(静止画素の再投影)、`SampleCatmullRom5` | `ZnShaders/Core/View.slang`、`ZnShaders/Core/Sampling.slang` |
| ✓ | テスト `TemporalAntiAliasingTest.*`(5 件)。壊して落ちることを確認: ディスオクルージョンを 0 → 残像のテスト(0.17 → 0.65)/ reactive を無視 → reactive のテスト / ジッタの符号の反転 → 縁のテスト(誤差 0.067 → 0.178) | `RendererTests/Private/TemporalAntiAliasingTest.cpp` |
| ✓ | 計測 `DISABLED_CompareResolveCostAt1080p` | `RendererTests/Private/TemporalAntiAliasingBenchmark.cpp` |

計測(RTX 3070・1920×1080・GPU 時間の中央値・Debug ビルド・検証なしのデバイス):
従来 0.22 ms / 既定(シャープンなし)0.34 ms / 既定 + RCAS 0.42 ms。内訳 Clear 0.02・Prepare 0.09・Resolve 0.24・Sharpen 0.08。
最適化で効いたもの: タップの重み(ジッタだけで決まる)をグループで 1 回だけ計算・履歴を 5 タップの Catmull-Rom(Resolve 0.27 → 0.24)。
効かなかったもの: 3×3 の色をグループ共有メモリのタイル(10×10)で読む(0.24 のまま。テクスチャキャッシュで足りている)= 入れていない。

設計どおりの性質: 混合は可逆トーンマップの空間なので、明暗差の大きい縁は暗い側へ寄る(テストは暗い値 0.02 / 0.12 で縁を測る)。

残り: シャープンのトーンマップ(uber post)への統合(約 0.08 ms 減の見込み)/ 半精度・中間データの詰め直し / 実機の目視 / §9 の第 2 段。
