# HDR 出力(HDR10 / scRGB)

状態: **実装済み(2026-10-04)**。既定は SDR(`r.HDR.Output 0`)で、SDR の経路と見た目は従来と同じ。

## 1. 方針(要約)

- **シーンだけを HDR にし、UI・オーバーレイ・置き換え表示は SDR として作って最後に「紙白」の明るさで重ねる。**
- **符号化は最後の 1 か所**(窓の合成の最終パス)。パイプラインは「表示リニア・1.0 = 100 nits・Rec.709 原色」までを作る。
- **SDR 出力はこれまでどおり**(トーンマップ + sRGB を FinalColor に書き、B8G8R8A8 のバックバッファへ貼る)。HDR 対応で SDR の画素は変わらない。
- **撮影(RenderCheck・サムネイル・viewport capture・スクリーンショット)は SDR の 8bit で固定。** HDR 表示中は紙白を 1.0 にして SDR へ落としてから読む。

参考にした事例(要点は §8): Polyphony Digital(GT Sport SIGGRAPH Asia 2018 / GT7 SIGGRAPH 2025・CEDEC 2026)、
Frostbite(GDC 2017)、Call of Duty: WWII(2018)、UE / Unity の公式ドキュメント、Microsoft の Advanced Color の資料。

## 2. 表示先の決定(UiRenderer)

窓ごと・毎フレーム、バックバッファを取る前に `UiRenderer::ResolveWindowDisplayOutput` が決める。

| CVar | 既定 | 意味 |
|---|---|---|
| `r.HDR.Output` | 0 | 0 = SDR / 1 = scRGB(R16G16B16A16_Float + `G10_NONE_P709`)/ 2 = HDR10(R10G10B10A2 + `G2084_NONE_P2020`) |
| `r.HDR.AllowOnSdrDisplay` | false | OS の HDR が無効なディスプレイでも HDR の経路で出す(検証用。DWM が SDR へ切り詰める) |
| `r.HDR.PeakNits` | 0 | トーンマップの到達点。0 = ディスプレイの申告値(`DXGI_OUTPUT_DESC1::MaxLuminance`。取れなければ 1000) |
| `r.HDR.PaperWhiteNits` | 0 | SDR の白(UI・オーバーレイ・置き換え表示)を置く明るさ。0 = OS の「SDR コンテンツの明るさ」(取れなければ 200) |

- HDR は**ディスプレイの HDR が OS で有効なとき**(出力の色空間が `G2084_NONE_P2020`)だけ効く。scRGB を既定の HDR 形式にしているのは
  Microsoft が汎用として勧める形(FP16・範囲外の値も運べる)だから。
- RHI: `SwapChain::SetColorSpace(SwapChainColorSpace)` が形式と色空間を組で切り替える(バックバッファを作り直す = GPU 完了待ち。稀な操作)。
  受け付けない色空間は**元の sRGB の形式へ戻して false**(中途半端な状態を残さない)。UiRenderer は拒否された色空間を覚え、要求かディスプレイが
  変わるまで再試行しない(毎フレームのバッファ作り直しを避ける)。
- `SwapChain::RefreshDisplayInfo()`: 窓のモニタ(`MonitorFromWindow`)が変わったとき・ファクトリが古くなったとき(`IsCurrent == FALSE` で作り直す)だけ
  DXGI の出力を列挙し直す。SDR 白レベルは通知が無いので 1 秒ごとに `QueryDisplayConfig` + `DISPLAYCONFIG_SDR_WHITE_LEVEL` で読み直す
  (値は 80 nits × SDRWhiteLevel / 1000)。窓が複数モニタにまたがるときは窓の中心側(`MonitorFromWindow`)のディスプレイに合わせる。
- 合成のシェーダ(RenderSystem)が無い構成は常に SDR。

## 3. 単位と成果(パイプライン)

`RenderView::GetDisplayOutput()`(`DisplayOutput{ mode, peakNits, paperWhiteNits }`)が表示先。**表示先は窓の性質**であって view の永続設定
(`RenderViewSettings`)ではない。結線層 `RenderViewport(graph, system, context, display)` が詰める。窓を持たない viewport(サムネイル・プローブ)は既定の SDR。

| 成果 | SDR 表示 | HDR 表示 |
|---|---|---|
| `FinalColor`(B8G8R8A8・sRGB) | 不透明の完成画像(α 未使用) | **シーンの上に重ねる SDR の層**(premultiplied α。Tonemap が (0,0,0,0) でクリアし、オーバーレイが One/InvSrcAlpha で積む) |
| `HdrOutputColor`(R16G16B16A16_Float) | 生成しない | **表示リニア・1.0 = 100 nits・Rec.709 原色**。上限はピーク。Rec.709 の外の色は負の成分として残る |

- オーバーレイ(グリッド・アイコン・デバッグ線・選択アウトライン・ギズモ・軸ナビ・メッシュ統計)は全部 α を One/InvSrcAlpha で積んでいるので、
  透明な層の上でそのまま正しい premultiplied α になる(確認済み)。
- 置き換え表示(DebugView・Wireframe)と、HDR に対応していない差し替え Tonemap は `HdrOutputColor` を出さない = **不透明の SDR 画像**として
  表示側が紙白で載せる。DebugView のシェーダは SDR のコード値のまま(法線などのデータ表示はコード値表示 = 0.5 → 128。変更なし)。
- `r.HistoryDebug`(LDR の履歴蓄積の検証)は SDR 表示専用(HDR 表示では FinalColor にシーンが無いので積まない)。
- `RenderPipeline::Render(..., RGTextureHandle* outHdrOutputColor)` が HdrOutputColor を返す。

## 4. トーンマップ(TonemapPass)

- SDR: `AddPass`(従来)。演算子 1/2 の式は不変。演算子 3(UCS)を追加。
- HDR: `AddPassHdr(..., peakNits)` → `PsTonemapHdr`。ピークは [250, 10000] nits に丸めて 1 nit 単位(ACES 表の作り直しを抑える)。
  - **ACES 2.0**(既定 `r.Tonemap 2`): `aces2::BuildParams(params, peak)` をピーク別に作る(表の探索は数 ms。プロセス内でピーク別に 4 個までキャッシュ)。
    出力の単位は **1.0 = 100 nits**(ピークではない。`Aces2OutputTransform.h` の注記を参照)。ガマット圧縮後の残差でピークをわずかに超える
    (1000 nits で 1006 nits)ので [0, peak] に収める。
  - **GT(Uchimura 2017)**(`r.Tonemap 1`): 最大表示輝度 P = ピーク / 100 nits。
  - **UCS**(`r.Tonemap 3`): Polyphony Digital が公開した GT7 のトーンマップ(MIT。`@thirdparty` + `gt7_tone_mapping.tps`)の移植。
    チャンネルごとのカーブ(収束するショルダー)の結果と、ICtCp で明るさに応じて彩度を落とした結果を 0.6 で混ぜる。Rec.2020 で処理して Rec.709 へ戻す。
    **SDR は「紙白 250 nits の HDR」として処理して 100/250 倍**する = 中間調の絶対輝度が SDR と HDR で揃う(0.18 → HDR 18 nits / SDR 0.072)。
    ACES(0.18 → 10 nits)より中間調が明るい。どちらを既定にするかは見た目の比較で決める(未決)。
- 画面フェード: SDR は符号化後に掛ける(従来)、HDR は表示リニアに掛ける(1 で完全な黒は同じ。途中の明るさの進み方は異なる)。
- 露出(手動・自動)は HDR でも同じ値。HDR だからといって露出を変えない(中間調はほぼ同じ所に来るので、ハイライトだけが伸びる)。

## 5. FXAA

HDR 表示では `HdrOutputColor` に掛ける(`FxaaPass::AddPassHdr`、RGBA16F の PSO)。FXAA の閾値は知覚的な明るさを前提にしているので、
luma は「紙白を 1.0 にして飽和させ sRGB 符号化した値」で測る(SDR と同じ感度。紙白より明るい所は区別しない)。補間はリニアの値のまま。

## 6. 窓の合成と符号化(DisplayCompositor)

HDR 表示の窓(UiRenderer)は次の順で描く。SDR 表示の窓は従来どおり(B8G8R8A8 のバックバッファへ直接合成・GameUi・ImGui)。

1. `AddComposeTarget`: 窓の合成先(R16G16B16A16_Float・表示リニア)を背景色(`ui.clearColor` を sRGB として紙白の明るさで)でクリア。
2. viewport ごとに `AddViewportComposite`: `HdrOutputColor` の上に FinalColor(SDR の層)を重ねて矩形へ書く。
   `HdrOutputColor` が無い viewport は FinalColor を不透明の SDR 画像として紙白で載せる。
3. `AddUiLayer`: GameUi・ImGui は **B8G8R8A8 の UI の層**((0,0,0,0) でクリア)へ既存の PSO のまま描く(premultiplied α になる)。
4. `AddEncode`: 合成先の上に UI の層を重ね、バックバッファへ符号化する。
   - scRGB: `表示リニア × 100/80`(scRGB は 1.0 = 80 nits)。負の値・1 超はそのまま。
   - HDR10: `Rec.709 → Rec.2020 → max(0) × 100 nits → PQ`。

SDR の層を HDR へ載せるときは、α で割って符号化を外し(sRGB → リニア)、紙白 / 100 を掛けてから **リニアで** α 合成する。
半透明の UI の見え方は SDR(sRGB 空間での合成)とわずかに異なる(Frostbite と同じ選択。UE の `r.HDR.UI.CompositeMode` は SDR の混ざり方を
保とうとする方式で、Zen は今は採っていない = §10)。

## 7. 撮影(SDR の 8bit で固定)

- viewport capture(RenderCheck・サムネイル・`viewport.screenshot`): HDR 表示の窓の viewport は `AddSdrResolve` で SDR 化してから読む
  (`HdrOutputColor` を紙白で割って飽和 → sRGB、その上に FinalColor を sRGB のまま premultiplied で重ねる)。窓を持たない viewport は常に SDR。
- スクリーンショット(`TakeScreenShot`): HDR 表示の窓は合成先 + UI の層を同じく SDR 化し、グラフ内で readback へ写して PNG にする
  (バックバッファは FP16 / 10bit なので直接は読まない)。
- RenderCheck は SDR(`r.HDR.Output 0`)で撮る。HDR の見た目の検証は §9 の数値テストと実機の目視。

## 8. 事例との対応

| 事例 | 採ったもの | 採らなかったもの |
|---|---|---|
| GT Sport(2018) | 1 枚の元画像から出力ごとに変換(SDR も HDR と同じ中間から作る)。ピークは機器ごとのパラメータ | 制作から BT.2020 の広色域(Zen は当面 Rec.709)。キャリブレーション画面(未実装 = §10) |
| GT7(2025)/ CEDEC 2026 | UCS トーンマップ(MIT 実装の移植)。SDR を「紙白 250 nits の HDR」として扱う考え方。HDR の範囲を出力段まで落とさない | 2 段の順応の自動露出・自動ホワイトバランス |
| Frostbite(2017) | **UI を別バッファの RGBA8(premultiplied)に描き、最終段でリニアにして合成 → 符号化**。符号化は最終パス 1 か所 | グレーディング LUT への焼き込み(Zen にグレーディングが無い) |
| CoD WWII(2018) | 撮影は SDR(EXR は将来)。PQ のデバッグ目安(0.5 ≒ 92 nits / 0.75 ≒ 983 nits) | UI をバックバッファへ直接描く方式(加算ブレンドが一致しない) |
| UE / Unity | 紙白(UI の明るさ)を独立したパラメータにする。OS の SDR 白レベルを既定にする | UE の「LDR の混ざり方を保つ」UI 合成(§10) |
| Microsoft | scRGB(FP16)を汎用の既定、HDR10 を選択肢。`IsCurrent` とモニタの判定で移動を検出。SDR 白レベルの取得方法 | `IDXGISwapChain4::SetHDRMetaData`(MaxCLL 等。§10) |

事例に共通して報告されている落とし穴: **色相を保つマッパーにすると、色相のずれを当てにして作った炎などの VFX が単色に見える**(Frostbite・CoD・GT)。
UCS はチャンネルごとのカーブの結果を 40% 残すことでこれを和らげている。ACES 2.0 は色相を保つ方なので、VFX の見え方は実機で確認すること。

## 9. 検証

| テスト | 何を確かめるか |
|---|---|
| `RendererTests: UcsToneMapping.MatchesOriginalSampleOutputs` | CPU 参照が元実装(gt7_tone_mapping.cpp 1.0 を /fp:strict でビルドした値)と一致(SDR / 1000 / 4000 / 10000 nits) |
| `UcsToneMapping.MidtonesMatchAcrossOutputsAndRespectPeak` | 中間調の絶対輝度が SDR と HDR で揃う・HDR は単調でピークを超えない |
| `Aces2OutputTransformHdr.OutputIsHundredNitsUnitAndBoundedByPeak` | ACES のピーク別パラメータの出力単位(1.0 = 100 nits)と上限 |
| `HdrOutputGpuTest.TonemapHdrMatchesCpuReference` | GPU の HDR トーンマップ(ACES・UCS)が CPU 参照と一致し、ピークを超えない |
| `HdrOutputGpuTest.EncodeMatchesScRgbAndPq` | UI の層の合成と scRGB / HDR10(PQ)の符号化が式どおり |
| `HdrOutputGpuTest.SdrResolveSaturatesAtPaperWhiteAndOverlaysInSrgb` | 撮影用の SDR 化 |
| `HdrOutputGpuTest.ViewportCompositeWritesOnlyTheRectangle` | viewport の矩形合成・置き換え表示の不透明扱い・背景色 |
| `HdrOutputPipeline.HdrDisplayProducesHdrColorAndTransparentOverlayLayer` | 空のシーンで、HDR 表示の Lit は HdrOutputColor(RGBA16F・有限・非負・ピーク以下・0 でない)+ 透明な FinalColor、SDR 表示と DebugView では HdrOutputColor 無し。HdrOutputColor を読み戻す = HDR のトーンマップと FXAA(r.AA 2)が実際に走る。宣言違反 0。FXAA が HDR でエッジを滑らかにするかまでは見ていない(シーンにエッジが無い) |
| `RhiTests: RhiTest.SwapChainSwitchesColorSpaceAndBackBufferFormat` | 色空間と形式の切り替え・拒否時に sRGB へ戻る・作り直したバッファで Present できる・サイズ変更で保たれる |
| `RhiTest.SwapChainReportsDisplayOfItsWindow` | 窓のディスプレイの情報が取れ、変化が無ければ列挙し直さない |

テストの検出力の確認(2026-10-04): scRGB の 100/80 倍を外す → `EncodeMatchesScRgbAndPq` が落ちる。HDR 時の透明な層を α = 1 でクリアする →
`HdrOutputPipeline` が落ちる。SDR の不変は既存の `TonemapPassGpuTest` と RenderCheck(`-RenderChecks`)で確認する。

**実機(HDR ディスプレイ)での目視は未確認。** この開発機のディスプレイは SDR(OS の HDR 無効・最大 240 nits)で、`r.HDR.AllowOnSdrDisplay 1` の
経路までしか通していない。

## 10. 未対応・今後

- **HDR ディスプレイでの目視**(VFX・半透明 UI・紙白の既定値・ACES と UCS の比較)。既定のトーンマップ(ACES / UCS)はその結果で決める。
- キャリブレーション画面(ピーク・紙白)。今は CVar と OS の値。
- 半透明 UI の SDR と同じ混ざり方(UI の下のシーンを SDR 相当へ寄せてから混ぜる方式)。
- HDR10 のメタデータ(`SetHDRMetaData`: MaxCLL / MaxFALL / マスタリング輝度)。
- 広色域(制作・レンダリングの Rec.2020)。今は Rec.709 で作り、HDR10 の出力段で Rec.2020 へ入れるだけ。
- HDR の撮影(EXR)。CoD のように識別用の情報を埋めると検査しやすい。
- ACES の 3D LUT 化(ピーク別に焼く)。今は毎画素の解析計算(従来どおり)。
- エディタの設定 UI(今はコンソールの CVar)。
