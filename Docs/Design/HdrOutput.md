# HDR 出力(HDR10 / scRGB)

状態: **実装済み(2026-10-04)**。既定は SDR(`r.HDR.Output 0`)で、SDR の経路と見た目は従来と同じ。

## 1. 方針(要約)

- **シーンだけを HDR にし、UI・オーバーレイ・置き換え表示は SDR として作って最後に「紙白」の明るさで重ねる。**
- **符号化は最後の 1 か所**(窓の合成の最終パス)。パイプラインは「表示リニア・1.0 = 100 nits・Rec.709 原色」までを作る。
- **SDR 出力はこれまでどおり**(トーンマップ + sRGB を FinalColor に書き、B8G8R8A8 のバックバッファへ貼る)。HDR 対応で SDR の画素は変わらない。
  SDR は 10 bit(R10G10B10A2)のバックバッファも選べる(`r.Output.SdrBits`。既定 8 = §11)。
- **撮影(RenderCheck・サムネイル・viewport capture・スクリーンショット)は SDR の 8bit で固定。** HDR 表示中は紙白を 1.0 にして SDR へ落としてから読む。
  SDR の 10 bit は読み戻した所で決まった整数の式で 8 bit へ落とす(§11.4)。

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
| `r.Output.SdrBits` | 8 | SDR 表示のバックバッファの bit 数。8 = B8G8R8A8 / 10 = R10G10B10A2(§11)。HDR 表示の間は記録だけ |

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
| `FinalColor`(B8G8R8A8・sRGB。SDR の 10 bit の窓のシーンは R10G10B10A2 = §11) | 不透明の完成画像(α 未使用) | **シーンの上に重ねる SDR の層**(premultiplied α。Tonemap が (0,0,0,0) でクリアし、オーバーレイが One/InvSrcAlpha で積む) |
| `HdrOutputColor`(R16G16B16A16_Float) | 生成しない | **表示リニア・1.0 = 100 nits・Rec.709 原色**。上限はピーク。Rec.709 の外の色は負の成分として残る |

- オーバーレイ(グリッド・アイコン・デバッグ線・選択アウトライン・ギズモ・軸ナビ・メッシュ統計)は全部 α を One/InvSrcAlpha で積んでいるので、
  透明な層の上でそのまま正しい premultiplied α になる(確認済み)。
- 置き換え表示(DebugView・Wireframe)と、HDR に対応していない差し替え Tonemap は `HdrOutputColor` を出さない = **不透明の SDR 画像**として
  表示側が紙白で載せる。DebugView のシェーダは SDR のコード値のまま(法線などのデータ表示はコード値表示 = 0.5 → 128。変更なし)。
- `r.HistoryDebug`(LDR の履歴蓄積の検証)は SDR 表示専用(HDR 表示では FinalColor にシーンが無いので積まない)。
- `RenderPipeline::Render(..., RGTextureHandle* outHdrOutputColor)` が HdrOutputColor を返す。

## 4. トーンマップ(TonemapPass)

- SDR: `AddPass`(従来)。演算子 1/2 の式は不変。演算子 3(UCS)を追加。
- **演算子の置き場(2026-12-03)**: 演算子は場面の見た目の値なので、ポストプロセスの設定 `TonemapParams::tonemapOperator`(`Gt` / `Aces2` / `Ucs`。既定 `Aces2`)が持つ。
  レベルでは `TonemapEffect` コンポーネント(Add Component の Rendering/Post Process/Tonemap)を PostProcessVolume / カメラに付けて上書きする(演算子は離散 = 重み 0.5 で切り替わる)。
  CVar `r.Tonemap` は開発用の強制: **0(既定)= 設定に従う**、1 = GT、2 = ACES 2.0、3 = UCS。下の「`r.Tonemap N`」は強制の値で、設定の同じ演算子と同じ画になる。
- HDR: `AddPassHdr(..., peakNits)` → `PsTonemapHdr`。ピークは [250, 10000] nits に丸めて 1 nit 単位(ACES 表の作り直しを抑える)。
  - **ACES 2.0**(設定の既定。強制は `r.Tonemap 2`): `aces2::BuildParams(params, peak)` をピーク別に作る(表の探索は数 ms。プロセス内でピーク別に 4 個までキャッシュ)。
    出力の単位は **1.0 = 100 nits**(ピークではない。`Aces2OutputTransform.h` の注記を参照)。ガマット圧縮後の残差でピークをわずかに超える
    (1000 nits で 1006 nits)ので [0, peak] に収める。
  - **GT(Uchimura 2017)**(`r.Tonemap 1`): 最大表示輝度 P = ピーク / 100 nits。
  - **UCS**(`r.Tonemap 3`): Polyphony Digital が公開した GT7 のトーンマップ(MIT。`@thirdparty` + `gt7_tone_mapping.tps`)の移植。
    チャンネルごとのカーブ(収束するショルダー)の結果と、ICtCp で明るさに応じて彩度を落とした結果を 0.6 で混ぜる。Rec.2020 で処理して Rec.709 へ戻す。
    **SDR は「紙白 250 nits の HDR」として処理して 100/250 倍**する = 中間調の絶対輝度が SDR と HDR で揃う(0.18 → HDR 18 nits / SDR 0.072)。
    ACES(0.18 → 10 nits)より中間調が明るい。どちらを既定にするかは見た目の比較で決める(未決)。
- 画面フェード: SDR は符号化後に掛ける(従来)、HDR は表示リニアに掛ける(1 で完全な黒は同じ。途中の明るさの進み方は異なる)。
- SDR は最後に出力のディザを掛ける(画面フェードの後 = FinalColor の bit 数へ丸める直前。§12)。HDR(`PsTonemapHdr`)には掛けない。
- 露出(手動・自動)は HDR でも同じ値。HDR だからといって露出を変えない(中間調はほぼ同じ所に来るので、ハイライトだけが伸びる)。

## 5. FXAA

HDR 表示では `HdrOutputColor` に掛ける(`FxaaPass::AddPassHdr`、RGBA16F の PSO)。FXAA の閾値は知覚的な明るさを前提にしているので、
luma は「紙白を 1.0 にして飽和させ sRGB 符号化した値」で測る(SDR と同じ感度。紙白より明るい所は区別しない)。補間はリニアの値のまま。

## 6. 窓の合成と符号化(DisplayCompositor)

HDR 表示の窓(UiRenderer)は次の順で描く。SDR 表示の窓は従来どおり(B8G8R8A8 のバックバッファへ直接合成・GameUi・ImGui)。

1. `AddComposeTarget`: 窓の合成先(R16G16B16A16_Float・表示リニア)を背景色(`UiRenderer.cpp` の定数 `kWindowClearColorSrgb` を sRGB として紙白の明るさで)でクリア。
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

## 11. SDR の 10 bit 出力(2026-11-05)

8 bit の SDR 出力は、暗い面・空・霧のゆるいグラデーションで帯(バンディング)が見える。対策の 1 つとして、SDR のバックバッファを
10 bit(R10G10B10A2_UNORM)にできるようにした(もう 1 つはディザ = §12)。**既定は 8 bit のまま**(10 bit を既定にするかは実機で見てから決める)。

### 11.1 下調べ: 今の SDR の経路と 8 bit に丸める所

| 段 | 形式 | 丸め |
|---|---|---|
| シーン(SceneColor・ブルーム後) | R16G16B16A16_Float | — |
| Tonemap(PsTonemap: トーンマップ → `LinearToSrgb` → 画面フェード) | FinalColor = B8G8R8A8_Unorm | **最初の 8 bit への量子化** |
| FXAA(`r.AA 2`) | FinalColor → FinalColor | エッジで混ぜて再び量子化 |
| オーバーレイ(グリッド・アイコン・デバッグ線・選択・統計・ギズモ・軸) | FinalColor へ One/InvSrcAlpha(sRGB の空間で混ぜる) | 同じ bit 数 |
| Composite(UiRenderer。PsComposite が SRV で読んで 1:1 で書く) | バックバッファ B8G8R8A8_Unorm | 値は変わらない(形式が違えば変換) |
| GameUi / ImGui | バックバッファへ直接 | 同じ bit 数 |

- **sRGB の符号化はシェーダ**(`Tonemap.slang` の `LinearToSrgb`)。ハードウェアの sRGB 形式は使っていない。R10G10B10A2 には sRGB の形式が無いが、
  符号化が初めからシェーダなので、8 bit と 10 bit で同じ式・同じ符号化前の色になる。
- **バックバッファだけ 10 bit にしても効かない**(シーンは FinalColor で 8 bit に丸まっている)。シーンの FinalColor(Tonemap・FXAA・オーバーレイ)も 10 bit にする。
- DebugView / Wireframe(置き換え表示)は自分の B8G8R8A8 を FinalColor にする(Composite はシェーダで読むので形式が違っても貼れる)。

### 11.2 決定

- `r.Output.SdrBits`(UiRenderer)= 8 / 10。毎フレーム `SwapChain::SetSdrFormat` で SDR の形式を合わせる(変わったときだけバッファを作り直す)。
  HDR の間は記録だけで、SDR へ戻るときに使う。合成のシェーダ(RenderSystem)の無い構成は 8 bit のまま。
- 表示先 `DisplayOutput::sdrBits` = **実際のバックバッファの形式**から(切り替えに失敗したら 8 bit = PSO と形式が食い違わない)。
  UiRenderer は SDR の窓の viewport にこれだけを渡す(ピーク・紙白は HDR でだけ意味を持つ)。窓を持たない viewport(サムネイル・プローブ)は 8 bit。
- `LdrOutputFormat(display)`(`ZnRenderer/Pipeline/LdrOutput.h`)= SDR かつ 10 bit なら R10G10B10A2、それ以外は B8G8R8A8。
  **HDR 表示の SDR の層(FinalColor・UI の層)は α を使うので常に 8 bit**(R10G10B10A2 の α は 2 bit)。
- FinalColor に描く PSO は 8 bit / 10 bit の **2 版を ctor で作り**(`CreateLdrPipelines`)、記録時に描く先の形式で選ぶ(`LdrPipelines::For`)。
  実行時に初見の PSO は増えない。対象: Tonemap・FXAA・グリッド・アイコン・地形ブラシの円・デバッグ線・マイクロポリゴンの表・
  選択アウトライン・メッシュ統計・ギズモ・軸ナビ。UiRenderer の Composite・GameUi・ImGui も 2 版(描く先 = バックバッファの形式)。
- アイコンは PSO を描画パケットが運ぶので、集める時点で view の表示先から選び、描くパス(EditorIconPass)が描く先の形式と一致することを確かめる(違えば CHECK)。

### 11.3 α

R10G10B10A2 の α は 2 bit。SDR で FinalColor / バックバッファの α を読む所は無い(スワップチェーンは `DXGI_ALPHA_MODE_IGNORE`・
窓の透過も DComp も使っていない・撮影は α を読まずに 255 を入れる)。α を読むのは HDR の合成(`DisplayComposite.slang`)だけで、
その層は 8 bit のまま。

### 11.4 撮影(スクリーンショット・viewport capture・RenderCheck)

- 受け手(PNG・サムネイル・`viewport.screenshot`・RenderCheck の比較)の約束は **BGRA8 のまま**。10 bit は読み戻した所で
  `ConvertRgb10A2ToBgra8`(c8 = (c10 × 255 + 511) / 1023 の整数の式 = 最も近い 8 bit の段。同じ入力なら必ず同じ出力)で 8 bit へ落とす。
  - スクリーンショット: `WriteScreenshotPng` がバックバッファの形式を受け取り、行ごとに変換する。
  - viewport capture: `HarvestCompletedCaptures` が回収時に変換する(読み戻しは 4 B/画素のまま)。
- **エディタの viewport は変換しない**: ランタイムの窓を子 HWND として埋め込むだけ(`NativeAppHost` / `ExternalHwndHost`)で、
  ピクセルのコピーも共有テクスチャも無い。10 bit のスワップチェーンを DWM がそのまま合成する = エディタでも 10 bit で出る。
- 10 bit で撮った画は 8 bit に落とした分だけ帯が戻る(撮影は 8 bit の約束)。帯の見え方の比較は実機の目視で行う。

### 11.5 検証

| テスト | 何を確かめるか |
|---|---|
| `RhiTests: RhiTest.SwapChainSwitchesSdrBackBufferBetween8And10Bit` | 8 / 10 bit の切り替え・SDR に使えない形式の拒否・HDR を挟んでも SDR の形式が保たれる・サイズ変更で保たれる・10 bit の画素の並び(R が下位 10 bit)を読み戻して確かめる |
| `RendererTests: LdrOutput.TenToEightBitIsNearestAndKeepsBgraOrder` | 10 → 8 bit の変換が全 1024 値で最も近い段・BGRA の並び・HDR の層は 8 bit |
| `SdrOutputBits.TenBitFinalColorMatchesEightBitWithFinerSteps` | sdrBits 10 の view の最終色が R10G10B10A2・8 bit との差が量子化の誤差(0.6 段 × 2)以内・8 bit で表せない値が半分以上(途中で 8 bit に丸めていない)・FXAA / グリッド / 軸ナビの 10 bit の PSO でデバッグレイヤーの ERROR 0 |

実機(Venice c01・Profile): `r.Output.SdrBits 10` で起動して「SDR のバックバッファの形式を切り替えました: 10 bit」。スクリーンショットは 8 bit の撮影と
99.99% の画素が ±1 以内(残りは同じ設定の 2 回の撮影でも違う画素と重なる)。**10 bit の帯の見え方の目視は未確認**(この開発機のディスプレイが
10 bit を出せるかを含め、人が実機で見る)。

## 12. 出力のディザ(2026-11-05)

SDR の帯のもう 1 つの対策。**最後に量子化する所**(SDR の FinalColor = 8 / 10 bit へ丸める直前 = PsTonemap の最後)で、
**符号化後の空間(sRGB)**に ±1 段の三角分布(TPDF)の雑音を足す。既定で有効(`r.Output.Dither 1`)。

| CVar | 既定 | 意味 |
|---|---|---|
| `r.Output.Dither` | 1 | 0 = 無し / 1 = ブルーノイズの三角分布 ±1 段(1 段 = 出力の bit 数。8 bit = 1/255・10 bit = 1/1023) |
| `r.Output.Dither.Animate` | false | 模様をフレーム番号でずらす。既定 false = 固定の模様(下の 12.1) |

### 12.1 式(`ZnShaders/PostProcess/OutputDither.slang`。C++ の対 = `OutputDitherMath.h`)

- 模様 = **64×64 のブルーノイズの表**(1 画素 1 バイト。raw バッファ)。`Engine/Tools/Python/gen_blue_noise.py` が void-and-cluster
  (R. Ulichney, SPIE 1913, 1993。σ = 1.5)で作り、`Renderer/Private/Post/BlueNoise64.inl` として埋め込む(種は固定 = 同じスクリプトから同じ表。
  実行時に作らない = 起動と構成で変わらない)。各値 0..255 がちょうど 16 回(一様分布)、低い周波数(0 < |k| ≤ 4)のパワーは白色雑音の 1/10000。
- 値 u =(値 + 0.5)/ 256 を三角分布の逆累積で [-1, 1] へ写す(平均 0・分散 1/6。±1 段の TPDF は量子化の誤差の平均と分散を入力によらなくする)。
- 足す量 = n × 振れ幅 / levels。**振れ幅は 0 と 1 から 1 段以内で比例して絞る**(真っ黒・真っ白は変えない = 画面フェードの黒・UI の白が濁らない。
  端から 1 段以内の画素だけ量子化の平均がわずかに偏る)。**RGB に同じ値**を足す(色の雑音を出さない)。
- 模様のずらし: R2 列(M. Roberts 2018。黄金比の 2 次元版)× 64 をフレーム番号から(`FrameOffset`)。**時刻・乱数の種は使わない**
  (同じフレームは必ず同じ画。撮影の 2 回撮りの一致を壊さない)。
  **既定は固定の模様**(`r.Output.Dither.Animate 0`): 動かすと止まった画面でも前後のフレームの画が ±1 段ずつ違い、フレーム間で画を比べるテスト
  (遠景影の有無のバイト一致・パストレーサの暫定フレームの判定・空の LUT の共有・async compute との一致 = 5 件)が全部落ちた。
  時間方向に動かす方が見た目は良いとされるが、±1 段では固定でも模様は見えない見込み。どちらを既定にするかは実機で見て決める。
- 掛けないもの: HDR の出力(表示側の符号化。今回の範囲外)・置き換え表示(DebugView / Wireframe はデータの表示で自前の符号化)・オーバーレイ
  (線・UI は帯が問題にならない)。FXAA(`r.AA 2`)はディザ後の値を混ぜる(エッジ以外はそのまま通る)。
- `TonemapPass::AddPass` の既定は「ディザ無し」(`OutputDitherSettings{}`)。掛けるのは TonemapNode(CVar)= パスを直接呼ぶテストは従来どおりの値。

### 12.2 検証

| テスト | 何を確かめるか |
|---|---|
| `RendererTests: OutputDither.BlueNoiseTableIsUniformAndBlue` | 表の各値が 16 回・低域のパワー / 白色雑音 < 0.01(実測 0.0001) |
| `OutputDither.TriangularMappingAndEndsAndFrameOffset` | 写像が単調で [-1, 1]・平均 0・分散 1/6・端はそのまま・ずらしはフレーム番号だけで決まり固定なら 0 |
| `OutputDitherGpuTest.RampLosesBandsWithinOneStep` | 出力で 4 段しか変わらないランプ: ディザ無しは 4 段の階段、ディザ有りは列の平均が 40 種類に細かくなり単調(帯が消える)・各画素はディザ無しから ±1 段以内・同じフレームは同じ画・ずらし有りはフレームで変わる・固定は変わらない(8 bit / 10 bit) |
| `OutputDitherGpuTest.BlackStaysBlack` | 黒の入力は全画素 0 のまま(8 bit / 10 bit) |
| `SdrOutputBits.TenBitFinalColorMatchesEightBitWithFinerSteps` | 符号化前の色の比較なのでディザを止めて撮る(`r.Output.Dither 0`) |
| RenderCheck `output-dither.json` | Sponza で: ディザ有り / 無しの差は ±1 段・ずらし有りと固定は違う画・10 bit の撮影は 8 bit と ±1 段(ディザ無し)/ ±2 段(ディザ有り)以内(RenderCheck.md §6f) |

**実機での帯の見え方の目視は未確認**(暗い空・霧・暗部のグラデーションで、8 bit + ディザ / 10 bit + ディザ / ディザ無しを人が見比べる)。

## 13. トーンマップの 3D LUT(2026-11-09・opt-in `r.Tonemap.Lut`・既定は変えていない)
- 動機: ACES 2.0 のフル出力変換を画素ごとに評価する Tonemap パスが 0.29 ms(UE は 3D LUT を 1 回引くだけで 0.07 ms。MeshletCookQuality.md の 11-06 の比較)。
- 形: `CsTonemapLutBake`(Tonemap.slang)が毎フレーム、演算子(r.Tonemap の GT / ACES 2.0 / UCS。同じ定数・同じ ACES の表・同じピーク)+ 符号化を size³ の RGBA16F
  (トランジェント `TonemapLut`)に焼く。PsTonemap / PsTonemapHdr は `lut.srv` が有効なら、露出・ローカル露出・カラーグレード・ビネットの後の値を log2 のシェーパーで引いて
  LUT を 1 回サンプルする(演算子は評価しない)。画面フェードと出力のディザは LUT の後(従来どおり)。
  - シェーパー: `TonemapLutEncode` = (log2(max(c, 2^-14)) + 14) / 24 → [0, 1]。2^-14(8 bit の 1 段に届かない黒)〜 2^10(どの演算子も白に張り付く)の 24 段で等間隔
    = 暗部ほど細かい。サンプルはテクセルの中心に乗せる(`TonemapLutUvw`)。
  - SDR は **sRGB 符号化した値**を焼く(補間が知覚の空間で起きる)。HDR は表示リニア(1.0 = 100 nits。上限ピーク)を焼く。
  - グレード・ビネットは LUT に入れない(画素ごと。空間で変わるビネットと、毎フレーム変わりうるグレードを LUT の作り直しの条件にしないため)。
- 精度(`TonemapPassGpuTest`。CPU 参照 `aces2::Apply` + sRGB との 8 bit の最大差): 画素ごと 1/255。LUT **33³ = 12/255・49³ = 5/255・65³ = 1/255**。
  ずれるのは彩度の高い赤・青(ガマット圧縮の非線形)で、UE と同じ 32³ では足りない。使うなら 65(274,625 テクセル = 1080p の画素の 1/8)。テストは 65 を画素ごとと同じ
  許容 ±2/255 で固定。
- GPU(c01・1080p・AA なし・統計なし・ABBA × 2・各 712 フレーム・`E:/Temp/tb/a90/ab90.py tonemapLut65`): Tonemap **0.292 → 0.061 ms** + LUT 焼き 0.035 ms = 0.096 ms
  (**−0.196 ms**)。フレーム 11.69 → 11.45 ms(A の 1 run は 10.08 = 既知の 2 状態)。UE の 0.07 ms との差は焼きの分。
- 焼きのキャッシュ(同日): LUT は TonemapPass の永続テクスチャ(SDR / HDR 別。`LutCache`)で、焼きに効く定数(演算子・ピーク・ACES の表の index・UCS の定数・一辺・SDR/HDR)の
  FNV-1a ハッシュが前回と同じフレームは焼かずに import して読むだけ。変わったフレーム(起動・r.Tonemap の切替・ピークの変更)だけ CsTonemapLutBake。
  A/B(同条件・`tonemapLut65c`): Tonemap **0.292 → 0.0625 ms・焼き 0(中央値)= −0.229 ms**、フレーム 11.70 → 11.47 ms。UE の 0.07 ms と同じ水準。
- 残り(未実施): OCIO などで焼いた外部の LUT を同じ口で読む
  (シェーパーの定義 = 上の log2 24 段・Rec.709 を揃える。ColorGrading.md G3)。既定化は RenderChecks と場面の画の確認の後(ユーザー判断)。
