# Zen ローカル露出 — 実装計画(L0〜L4 の作業分解)

`LocalExposurePlan.md`(方針)を、現在の実装に合わせて**着手できる単位**へ分解したもの。2026-10-05 のコード確認と、
Codex との相互レビュー(トピック `local-exposure-impl-plan`)に基づく**提案**であり、実装済みの仕様ではない。完了した段階の仕様は
`LocalExposure.md`(新規)へ書き、本書からは消す。方針書が「候補」「検討」としていた点を §1 で決めている。

読んで確かめたもの: `Pipeline/Nodes/{ExposureNode,PostProcessNode,TonemapNode,UpscaleNode,TaaNode}.cpp`、`XessUpscalerNode.cpp`、
`ZnShaders/PostProcess/{Tonemap,ExposureState,AutoExposure}.slang`、`PostProcess/{BloomParams,ExposureParams}.h`、
`RenderPipelineRecipe.cpp`、`RenderViewSettings.h`(`IsShown`)。それ以外は「未確認」と明記している。

## 0. 現状の事実

| 事実 | 根拠 |
|---|---|
| 測光は内部解像度・Bloom 合成後の SceneColor。Exposure は `AfterPostProcess, 50`(Main と DebugView) | `ExposureNode.cpp:30, 59`、`PostProcessNode.cpp:135-145` |
| SSR の色履歴は TAA 後・DOF / MB / Bloom より前に取る | `PostProcessNode.cpp:76-81` |
| Upscale は `AfterPostProcess, 100`、Tonemap は Main だけの `BeforeOutput, 10`。Tonemap の入力は **OutputColor(出力解像度)** で 1:1 Load | `UpscaleNode.cpp:15`、`TonemapNode.cpp:15-18, 37`、`Tonemap.slang:104-111` |
| SDR / HDR・3 演算子とも共通の `LoadExposedScene` を通る(適用点は 1 か所で済む) | `Tonemap.slang:124, 151` |
| 表示露出 = 状態バッファが有効ならその値、無ければ渡された Manual 値。**Auto のとき ExposureNode は `manualExposure` を設定しない** | `ExposureState.slang:17-28`、`ExposureNode.cpp:48-61` |
| 自動露出の倍率 = `middleGray / 測光輝度 × 2^補正EV`。適応 EV は補正を含まない。初回 / リセットは目標値へスナップ。`middleGray` は `ExposureParams` の値(既定 0.18)。Manual も同じ変換で補正を含む | `AutoExposure.slang:160-184`、`ExposureParams.h:90, 101-104` |
| TAA は AA モードが Taa のときだけ。Off / FXAA はジッタ無し。XeSS は `AfterPostProcess, 0` で内部解像度の SceneColor を読み、SceneColor は触らない(= 局所露出が読む色はジッタ入り・未再構成)。内部 = 出力のとき Upscale は `UpscaledColor` を使わない | `TaaNode.cpp:52-55, 67`、`XessUpscalerNode.cpp:78-86`、`UpscaleNode.cpp:36-46` |
| 既存のヒストグラムは「16×16 のグループが groupshared の整数へ `InterlockedAdd` → グローバルの raw バッファへ `InterlockedAdd`」 | `AutoExposure.slang:42-89` |
| Params の共通形式: `ZNSTRUCT` + `override_<名前> : 1` + `EditCondition` + `IsActive()` + 手書きの `BlendOverridden` | `BloomParams.h:10-31` |
| ポストの子機能は `IsShown(flag)` が親 `PostProcessing` も要求する。PIE / ゲームはショーフラグを見ない | `RenderViewSettings.h:242-253` |
| 標準構成はノード id の列。`Exposure` の後に `Upscale`、`Tonemap` | `RenderPipelineRecipe.cpp:314-319` |

Codex が確認し、こちらでは未読のもの(各ステップの最初に確かめる): Main 分岐の測光前の色へ診断球を描く(`DebugSpheresNode.cpp:102`)/
プレビュー・サムネイルは標準パイプラインで基底を Manual にするだけ(`PreviewViewportSession.cpp:310-319`、`AssetThumbnailSubsystem.cpp:213-221`)/
反射プローブのキャプチャは Tonemap を通らない(`EnvironmentNode.cpp:327-388`)/ Registry に汎用の有限値保証は無い(`PostProcessResolve.cpp:12`)/
`PostProcessRegistry.md` の slot 順と型一覧は実装より古い(`PostProcessRegistry.cpp:43`)。
未確認: RenderGraph / RHI が 3D テクスチャの UAV 書き込みと PS からの SRV 読みを今の形で通せるか(Volumetric Fog が使っているはず)。

## 1. 決めたこと

### D1. ピボットは全体露出から求める(画面平均を使わない)
```text
E = ResolveExposure(露出状態, manualExposure)      // 表示に実際に掛ける倍率と同じ値
p = log2(middleGray) - log2(E) + compensationEV    // = いまの全体露出が「中間」とみなすシーン輝度(補正を除く)
```
- 方針書の「画面の有効画素の平均」は採らない。フレームごとの画面統計なので、明るい物体が画面に入るだけで全画素の補正が同時に動く
  (局所露出が作る露出ポンピング)。露出由来なら自動露出の時間適応にそのまま乗り、Manual でも同じ式で定義できる。追加の統計パスも要らない。
- 補正 EV を除くので、`compensationEV` を変えても局所コントラストは変わらない(トーンマップ前の色が一様に 2^ΔEV 倍になるだけ)。
- **代償**: 方針書の「均一画像では全体の明るさを変えない」は取り下げる。不変なのは「B = p の均一画像」と「中立設定(strength 0 / 両 contrast 1)」。
  暗い均一画面は持ち上がり、明るい均一画面は抑えられる。
- HDR を k 倍・E を 1/k 倍すると p も log2(k) 動き、補正は不変(テストにする)。
- Auto で露出状態が未初期化のフレームは `manualExposure` の既定値(1.0)へ落ちるが、**`ExposureNode` は変えない**(実装時に取り下げ)。
  状態が初期化されないのは測光できる画素が 1 つも無い(全画素の輝度が 0)ときだけで(`AutoExposure.slang:68, 153-156`)、
  1 画素でも測れれば同じフレームの Tonemap より前に初期化される。全画素が黒なら補正は 0(D2)なので、ピボットの値は結果に出ない。
- 自動露出のリセット(カメラカット)で p は 1 フレームで飛ぶ。初期版は時間履歴を持たないので、これは仕様(L3 で動画を確認)。

### D2. 数式
初期版は detail の倍率を 1 に固定する(操作項目に出さない)。輝度は `ZnShaders.Core.Color.Luminance`。

```text
r = clamp(log2(Y) - p, -16, +16)                 // ピボット相対の log 輝度
b = lerp(b_edge, b_soft, softMix)                // base(D3 のグリッドの slice と広域 blur)
s = shadowContrast, h = highlightContrast, w = 1 EV(固定の遷移半幅)
t = (b + w) / (2w)
I(b) = -3w/16                       (b <= -w)
       w * (2 t^3 - t^4 - 3/16)     (-w < b < w)
       b - 3w/16                    (b >= w)
F(b) = s * b + (h - s) * I(b)                    // F(0) = 0、F'(b) = lerp(s, h, smoothstep(-w, w, b))
deltaEV = strength * clamp(F(b) - b, -maxDarkenEV, +maxBrightenEV)
出力 = SceneColor.rgb * E * exp2(deltaEV)        // RGB に同じ倍率(色の比を保つ)
```
- 方針書の `c(B)` の区分式は p で傾きが折れる。c を補間する形は `c'(b)·b` の項で傾きが負になり得るので、**傾きを補間して積分した F** にする
  (s, h ∈ [0, 1] なら単調・C1)。
- detail は `r - b` で、detail 倍率 1 のとき `lTarget - l = F(b) - b`。クランプは最終の補正量に掛かる(上限 EV の契約を保つ)。
  クランプが効く境界で傾きは折れるので、L3 で境界の ROI を見る。
- `Y <= 0` と非有限の画素は統計(D3)から除く。適用側は `Y <= 0` なら deltaEV = 0(黒は黒のまま)。
- 情報の無い場所は**補正しない**: グリッドの slice の重みが `1e-6` 以下なら b_edge の代わりに b_soft を使い、広域 base も空(画素数 0)なら deltaEV = 0。
  (b = r へ倒すのは誤り。r = b = -4・s = h = 0.5 で F(b) - b = +2 EV になり、情報が無いのに持ち上がる。)softMix = 0 / 1 / 中間のそれぞれでテストする。
- strength 0、または s = h = 1 のときはパスを積まず、Tonemap も追加の読みをしない(既存の画像とビット一致)。無効時に入力を新たに sanitize しない。

### D3. グリッド(整数の固定小数点で集計する)
- 寸法: タイル = **内部解像度の 32×32 画素**。`Gx = ceil(内部幅 / 32)`、`Gy = ceil(内部高 / 32)`、輝度軸 `Gz = 33`(-16〜+16 EV・1 EV 刻み)。
  1920×1080 で 60×34×33。グリッド座標 = `uv × 内部寸法 / 32 - 0.5`(端のタイルは画面からはみ出すので `uv × G` ではない)。
- **集計**(`CsLocalExposureSplat`。16×16 のグループ = タイルの 1/4): 各画素が r の隣接 2 ビンへ線形の重みを分け、
  `(Σ 重み × (r + 16), Σ 重み)` を groupshared の `uint` へ `InterlockedAdd`、グループの最後にグローバルの raw バッファ(`uint × 2 × Gx·Gy·Gz`)へ
  `InterlockedAdd`。既存の `CsAutoExposureHistogram` と同じ形。
  - float の atomic は使わない。整数の加算は順序に依らないので**結果がビット一致で決定的**(1 タイル 1 グループの gather も検討したが、
    33 ビン × 全画素の走査になり仕事量が 33 倍になるので採らない)。
  - 符号化: 値 `v = round((r + 16) × 256) ∈ [0, 8192]`、隣接 2 ビンの重み `q0 + q1 = 64`(整数。上端のビン 32 へ二重に入れない)。
    ビンごとに `(Σ q·v, Σ q)` を積み、復号は `Σ q·v / (256 × Σ q) - 16`。1 タイル 1024 画素が同じビンへ最大値で入っても
    `Σ q·v ≤ 64 × 8192 × 1024 = 2^29`、`Σ q ≤ 65,536` で `uint32` に収まる(定数の式とテストで固定する)。
  - 広域 base 用に、タイルごとの `(Σ v, 画素数)` も同じパスで集計する(ビン分けなし。`Σ v ≤ 8,388,608`)。
  - raw バッファはグラフ所有の一時資源で、**初期値は保証されない**(プールは再利用時にクリアしない・確保時もゼロ埋めしない = Codex 確認
    `RenderGraphPool.cpp:212`、`DeviceD3D12.cpp:611`)。**毎フレーム Splat の前に全領域を 0 にするパス**を積み、RG の依存を宣言する(後段でのクリアはしない)。
- **変換と平滑化**(`CsLocalExposureFilter`): raw バッファ → `R32G32_Float` の 3D テクスチャ(和と重み)。
  XYZ を `[1,4,6,4,1]/16` の分離フィルタで平滑化(和と重みを別々に。割るのは slice の後)。広域 base は 2D(`Gx×Gy`)で同じカーネルを XY に 2 回。端は clamp。
- **slice は Tonemap の PS**(出力解像度): 出力画素の色から r を求め、3D テクスチャを `(グリッド座標 xy, r + 16)` で 1 回、広域 base を 1 回引く。
  `SampleLevel` へ渡す座標は `(グリッド座標 + 0.5) / グリッド寸法`(セル中心の座標から正規化し直す)。
  「内部解像度の局所 EV マップを作って拡大する」形は採らない(解像度差・輪郭の復元の問題が、出力解像度の色をガイドにした slice で要らなくなる)。
  入力のジッタ(TAA / XeSS)はグリッド座標に足さない。残るジッタ依存は L3 で測る(D6)。
- 品質基準: 小さい画像で、(a) グリッド演算そのものの CPU 実装、(b) 直接の bilateral(空間 × log 輝度の重み)の CPU 実装、の 2 つを用意する。
  (a) との差は演算誤差の範囲、(b) との差は「グリッド化による近似」として記録する。

### D4. ノードと product
- 新ノード `LocalExposureNode`(id `LocalExposure`): `AfterPostProcess, 75`・Main 分岐。`Requires<SceneColorProduct>`・`Requires<ExposureProduct>`、
  `Produces<LocalExposureProduct>`。標準構成(`RenderPipelineRecipe.cpp:314-319`)の `Exposure` の後へ足す。
- `LocalExposureProduct` = グリッド(3D)と広域 base(2D)の RG ハンドル、グリッド座標の倍率、ピボット用の `middleGray` / `compensationEV`、解決済みの Params。
  **無効なフレームは書かない**。Tonemap は `Optional<LocalExposureProduct>`(このノードの無い構成・無効なフレームで既存どおり動く)。
- p は Tonemap の PS が E から求める(露出の解決はすでに PS にある)。グリッドは r = log2(Y) - p で作るので、Splat も露出状態を読む
  (同じフレームの Exposure の後。同じ RG ハンドルの読みを宣言する。Tonemap は `SrvPixel`(`TonemapPass.cpp:112-116` = Codex 確認)、Splat は `SrvCompute`)。
  絶対 log 輝度で積んで最後に p を引く形は採らない(ビンの所属と範囲のクランプが変わり、33 ビンをピボット近傍へ割り当てられない)。
- 一時リソースはすべてグラフ所有・フレーム間の履歴なし。Graphics キュー上の compute(async にしない)。
- Tonemap の定数へグリッド / 広域 base の SRV index を足す。無効 = `0xFFFFFFFF` で分岐(index はパス定数で一様 = `nonuniform` 不要)。PSO は増やさない。
- 共有の式(r・F・deltaEV)は `ZnShaders/PostProcess/LocalExposure.slang`、CS のエントリは `Passes/LocalExposure.slang`。Tonemap と CS が同じ式を import する。

### D5. Params と適用条件
`LocalExposureParams`(Renderer Public `ZnRenderer/PostProcess/`。既存の共通形式)と `LocalExposureEffect`(RenderIntegration)。

| 値 | 既定 | 範囲 | 補間 |
|---|---:|---:|---|
| strength | 0 | 0〜1 | 線形 |
| shadowContrast | 0.5 | 0〜1 | 線形 |
| highlightContrast | 0.5 | 0〜1 | 線形 |
| maxBrightenEV | 2 | 0〜8 | 線形 |
| maxDarkenEV | 2 | 0〜8 | 線形 |
| softMix | 0 | 0〜1 | 線形 |

- 各値に `override_<名前> : 1`。`IsActive()` = `strength > 0`。サイズ(28B)をテストで固定する。Effect コンポーネントは既定のまま(自動で強度を上げない)。
- 範囲と有限値は 2 か所で保証する(Registry には手を入れない):
  (1) `BlendOverridden` の中で、補間の**前に** dst / src の対象値を有限化する(`pp::BlendLinear` は `current + (target - current) × alpha` なので、
  下位の層が NaN だと上位の層が重み 1 で上書きしても NaN が残る = Codex 確認 `PostProcessBlend.h:16`)。
  (2) ノードが読む時点の `Sanitized()`(範囲のクランプ。非有限は既定値へ戻し 1 回警告)。
- 積む条件 = `IsShown(ShowFlags::PostProcessing)` かつ `IsActive()` かつ中立でない(D2)。専用のショーフラグは足さない。
- 開発用 CVar `r.LocalExposure`(0 = 強制無効)は `ApplyDevelopmentPostProcessOverrides` だけが読む(既存の作法)。
- DebugView 分岐は Tonemap を通らないので対象外。Main に診断球を描いているあいだ(`DebugSpheres`)は無効にする(照明の診断の明るさを変えない)。
- プレビュー / サムネイルは基底が strength 0 でも Volume が効き得るので、パイプラインの desc で積まない(L2 で入口を確かめて決める)。
- 反射プローブのキャプチャ・SSR 色履歴・測光は構造上、補正前の色を読む(§0)。L2 のテストで固定する。

### D6. 検証の置き場所
- 数式と Params = CPU のテスト。グリッド = GPU readback と CPU 実装の比較。統合 = `CapturePipelineFrames` 系の合成シーン(RendererTests)。
- 自動露出の適応は**実時間**で進む(`ExposureNode.cpp:19, 60`。`view.SetTimeSeconds` は使われない)。On / Off で露出状態の一致を見るテストは、
  処理時間の差で正常でも崩れる。`AutoExposurePass::AddPasses` は時刻を引数で受ける(`AutoExposurePass.h:41-42`)ので、パス単体のテストは固定の時刻列を渡せる。
  パイプライン全体で比べるテスト(L2-2)には、`ExposureNode` へ時刻を差し込む入口が要る(L2-2 で入れる)。初期履歴も揃える。
- 本番経路 = RenderCheck: `gpu-validation` に局所露出 On の撮影を足す。新シナリオ(窓のある暗室)は `differs`(On / Off)。既存シナリオは既定 0 なので不変。
- 画質のしきい値は「正しい実装の実測」と「壊した実装の実測」の両方を書いて間に置く。補正を全部 0 にしても通る指標にしない。

## 2. ステップ

各ステップは「ビルドが通り、関係するテストが通り、数値を記録した」で完了。新規の `.cpp` / `.h` / `.slang` を足したステップは Sharpmake 再生成。
描画を変えたステップ(L2 以降)は `.\Verify.ps1 -SkipTests -RenderChecks` も回す。

進捗(2026-10-05): L0-1 と L1-1 のコードとテストは入った(`LocalExposureMath.h` / `LocalExposureParams.h` / `LocalExposureEffect.h` / 登録 / `r.LocalExposure`。
RendererTests `LocalExposureMath.*` 6 件・`LocalExposureParams.*` 7 件(Volume の重なり・カメラ層・CVar を含む)、RenderIntegrationTests
`PostProcessEffectComponent.LocalExposureEffect*` 2 件が通る。C# ラッパー `NativeComponents.g.cs` も再生成済み)。Codex の実装レビュー(トピック `local-exposure-impl-l0-l1`)は 2 巡で指摘なし。
「壊す」確認(2026-10-06 実測。5 か所を同時に壊して 1 回ビルドし、戻して再ビルド後に全件通過を確認):

| 壊し方 | 落ちたテスト |
|---|---|
| `BlendOverridden` の補間前の有限化・範囲寄せを外す | `LocalExposureParams.NonFiniteLayerDoesNotPoisonTheBlend`、`.HugeFiniteLayerDoesNotCancelTheOverride` |
| `softMix` の override 判定を外す | `LocalExposureParams.BlendsOnlyOverriddenFields` |
| `Pivot` の `+ compensationEV` を外す | `LocalExposureMath.PivotIgnoresExposureCompensation` |
| `LocalExposureEffect::ApplyTo` を空にする | `PostProcessEffectComponent.LocalExposureEffectAppliesItsParamsToTheLayer` |
| `r.LocalExposure` の適用を無効にする | `LocalExposureParams.DevelopmentCVarOverridesStrengthOnly` |

L1-2(グリッドの集計と平滑化)も入った(2026-10-06。`Passes/LocalExposure.slang`・`ZnShaders/PostProcess/LocalExposure.slang`・`Post/LocalExposurePass.{h,cpp}`、
RendererTests `LocalExposureGridTest.*` 6 件)。D3 から変えた点:
- **平滑化後のグリッドは 3D テクスチャではなく raw バッファ**(集計バッファと同じ並びの float)。読み戻して CPU 実装と突き合わせるのが容易で、
  3D テクスチャの UAV 書き込みに依存しない。適用側(L2-1)はバッファから 8 点を読んで自前で補間する。3D テクスチャ化(1 サンプル)は L3-2 の計測を見てからの最適化。
- 平滑化は 1 軸 1 パス(X → Y → 輝度。エントリは 1 つで軸を定数で切り替える)。広域 base 用のタイルは 9 タップの二項カーネル
  `[1,8,28,56,70,56,28,8,1]/256` を X と Y に 1 回ずつ。**端は 9 タップの座標を 1 回だけ端へ寄せる**(D3 の「同じカーネルを 2 回」を端で寄せながら行うのとは、
  端の数タイルで値が異なる。例: 左端だけに値があるとき左端は 163/256、2 回方式なら 142/256。仕様は 9 タップ 1 回とし、端の値はテストの定数で固定した)。
- クリアは 1 スレッド 1 タイルの 2 次元ディスパッチ(全語を 1 次元に並べると 8192×8192 でグループ数が 1 軸の上限 65535 を超える)。
- 集計は GPU と CPU で**完全一致**、平滑化後は相対 1e-5 で比べる(テストの入力は丸めの境界から 1/4 目盛り離した輝度)。

| 壊し方(L1-2) | 落ちたテスト |
|---|---|
| クリアのディスパッチを外す | `IsDeterministic`、`PreviousFrameDoesNotLeakThroughPooledBuffers`(1 フレーム目の CPU 一致は通る = 新品のバッファがたまたま 0 のため。漏れは 2 フレーム目で検出) |
| 上側のビンへの加算を外す | `MatchesCpuReferenceOnNonMultipleOfTileSize`、`OnePixelImage`、`FullTileAtMaximumDoesNotOverflow` |
| 輝度軸の平滑化のタップを外す | 上の 3 件 + `UnmeasurablePixelsAreExcluded`、`PreviousFrameDoesNotLeakThroughPooledBuffers` |
| シェーダのピボットから補正 EV を外す | `PivotFollowsExposureAndCompensationOnGpu`(CPU のピボット計算を通さない期待値) |
| 広域 base のカーネルを 7 タップにする | `EdgeSmoothingMatchesIndependentConstants` ほか 6 件 |

RendererTests `LocalExposureGridTest.*` は 8 件(Codex の実装レビュー `local-exposure-impl-l1-2` の指摘 3 件を反映後)。8192×8192 級の入力は実機では回していない(入力テクスチャが 1 GB になる。ディスパッチ数は式で確認)。

L2-1 と L2-2 / L2-3 の一部も入った(2026-10-06。`Pipeline/Nodes/LocalExposureNode.{h,cpp}`、`LocalExposureProduct`、Tonemap の適用とデバッグ表示
`r.LocalExposure.DebugView`、`RenderPipelineDesc::enableLocalExposure`、テスト専用の `Passes/LocalExposureTest.slang`。
RendererTests `LocalExposureGridTest.*` 15 件・`LocalExposurePipeline.*` 3 件。Codex の実装レビュー `local-exposure-impl-l2` は 2 巡で新規指摘なし)。D4 / D5 から変えた点:
- 適用はバッファから 8 点(セル)+ 4 点(タイル)を読んで Tonemap の PS が補間する(上の「raw バッファ」の帰結)。
- 無効なフレームは成果を書かない。Tonemap は `Optional<LocalExposureProduct>`。成果が無いときのシェーダの経路は従来と同じ式(`scene * exposure`)。
- プレビュー / サムネイルは `RenderPipelineDesc{ .enableLocalExposure = false }` でノードごと外す。

| 壊し方(L2) | 落ちたテスト |
|---|---|
| Tonemap が補正を 2 回掛ける | `TonemapAppliesTheCorrectionExactlyOnce` |
| Tonemap が補正を掛けない | 同上 + `LocalExposurePipeline.*` 2 件 |
| softMix を無視する | `ApplyMatchesCpuSliceAtDifferentResolution`、`EdgeAwareBaseKeepsFullCorrectionNextToAStep` |
| タイル座標の -0.5 を外す | `ApplyMatchesCpuSliceAtDifferentResolution`、`TileCentreLandsOnIndependentConstants` |
| 統計が無くても base ありとする / セルが空でも広域 base へ倒さない | `EmptyStatisticsFallBackToSoftBaseThenToNoCorrection` |
| HDR の Tonemap がグリッドを渡さない | `EveryOperatorAndOutputAppliesTheSameCorrection` |

パイプライン全体の実測(仕切り部屋・点光源・GT): 暗く写る露出で線形平均 0.063 → 0.099、明るく写る露出で 0.761 → 0.474。
強度 0 / 中立は既存画像とバイト一致。自動露出の状態(EV100・露出)は局所補正の有無で完全一致。

**未了**:
- 直接 bilateral(空間 × log 輝度)の CPU 実装との差の記録(D3 の品質基準 (b))。
- 未検査の経路: view の PostProcessing ショーフラグを落としたとき(撮影ハーネスがショーフラグを渡せない)、`TonemapNode` の HDR 分岐が成果を渡すこと
  (パスの HDR 入口は検査済み)、SSR 色履歴と反射プローブの非汚染(ノードは SceneColor を読むだけ = 構造上)、EditorRuntime が `enableLocalExposure = false` を指定していること。
- 2 view・リサイズ・Bloom async On / Off での確認(L2-3)、`gpu-validation` シナリオへの On の撮影の追加。
- L0-3(検証シーン: 窓のある暗室など)、L3(動画・AA モード・性能・文書)。F を `c(b)·b` に替える壊し方は未実測。
`r.LocalExposure` は 0 = 強制無効 / 1 = 設定に従う / 2 = 強制 On(strength 1。検証用)。

| # | 作業 | 主なファイル | 完了条件(テスト。「壊す」= 1 回確かめて戻す) |
|---|---|---|---|
| L0-1 | 数式の CPU 実装(D1・D2)とテスト | `RendererTests/Private/LocalExposureTest.cpp`(新規)、`ZnRenderer/PostProcess/LocalExposureMath.h`(仮) | `PivotAndCompensation`(補正 EV を変えても deltaEV 不変、k 倍不変)、`MonotonicTransition`(F が単調・F(0)=0・傾きが連続)、`ClampBounds`、`Neutral`(strength 0 / s=h=1 で 0)。壊す: ピボットから補正の除去を外す / F を `c(b)·b` に替える → 対応するテストが落ちる |
| L0-2 | (取り下げ。D1 の注記のとおり `ExposureNode` は変えない) | — | — |
| L0-3 | 検証用の合成シーン(窓のある暗室・薄い柱と空・暗所の小さな発光面・均一グレー・色票)と領域ごとの線形平均の読み出し | `RendererTests/Private/TestLocalExposureScenes.h`(新規) | Off の基準画像と数値(補正前 HDR・全体露出・表示値)が出る |
| L1-1 | `LocalExposureParams` / `LocalExposureEffect` / 登録 / Binder / `Sanitized()` / `r.LocalExposure` | `PostProcess/LocalExposureParams.h`、RenderIntegration `PostProcess/LocalExposureEffect.h`、`PostProcessBinders.cpp` | 保存 → 読み戻し、override 無しで不変、Volume の重なりとカメラ層の優先、NaN / Inf は既定値へ戻り、有限な範囲外(例 strength = 2)は上下限へクランプ、**不正な下位層(strength = NaN)+ 有効な上位層(重み 1)で上位の値になる**、サイズ 28B。壊す: `BlendOverridden` の override 判定を外す / 補間前の有限化を外す → 落ちる |
| L1-2 | グリッドの集計・変換・平滑化(D3)と CPU 実装 2 種 | `Passes/LocalExposure.slang`、`ZnShaders/PostProcess/LocalExposure.slang`、`Post/LocalExposurePass.{h,cpp}` | 1×1・32 の倍数でない寸法・全黒・疎な輝点・全画素が同じビン(桁あふれしない)で CPU のグリッド実装と一致。2 回実行してビット一致。直接 bilateral との差を表で記録。空セル(edge だけ空 / 両方空)× softMix 0 / 1 / 中間で D2 の契約どおり。壊す: Splat 前のクリアを外し**非ゼロで汚した資源から始める** / 重みで割らない → 落ちる |
| L2-1 | ノード・product・Tonemap の slice(D4)。デバッグ表示(base / detail / deltaEV / クランプされた画素) | `Pipeline/Nodes/LocalExposureNode.{h,cpp}`、`TonemapPass.cpp`、`Tonemap.slang`、`RenderPipelineRecipe.cpp` | strength 0 と中立で既存画像と**ビット一致**。窓のある暗室で「暗部の平均が上がり、窓の平均が下がる」(方向と量を CPU 実装の予測と比べる)。色票で補正前後の RGB 比が一致。SDR / HDR × 3 演算子。壊す: 補正を 2 回掛ける / deltaEV を 0 にする → 落ちる |
| L2-2 | 非汚染(D5) | 同上 | 同じ入力・**固定の時刻列(D6)**・同じ初期履歴で On / Off の露出状態 12B、SSR 色履歴、反射プローブの成果が一致。入力は補正でヒストグラムが確実に変わる**非対称な明暗分布**。壊す: 補正後の色を測光へ渡す → 落ちる |
| L2-3 | 適用条件とグラフ | 同上 | `PostProcessing` を落とした view・DebugView・診断球表示・プレビュー / サムネイルで積まれない。2 view・リサイズ・Bloom async On / Off・無効フレームで未割当 SRV を読まない。`gpu-validation` に On の撮影を足して ERROR 0 |
| L3-1 | 動画と AA モード | RenderCheck の新シナリオ、`RendererTests` の連続フレーム | TAA / XeSS(拡大と等倍)/ Off / FXAA / パストレーサ × カメラ移動・カット・点灯消灯。指標: 輪郭 ROI の明側 / 暗側のオーバーシュート、静止カメラのジッタ列での deltaEV の時間方向の標準偏差。ちらつきが出たら原因を特定してから履歴の要否を決める(固定の混合率で隠さない) |
| L3-2 | 性能 | `DISABLED_LocalExposurePerformance` | 集計 / 変換・平滑化 / Tonemap の増分の median・p95、メモリ。実機・ドライバ・内部解像度を併記。合格 ms は決めない(表を出す) |
| L3-3 | 文書 | `LocalExposure.md`(新規)、`RenderPipeline.md`、`PostProcessVolume.md` / `PostProcessRegistry.md`(古い記述の訂正を含む)、`RenderCheck.md` | 実装に合わせた仕様・既知の制約・テスト結果 |

## 3. 範囲外(L4 以降)
detail の倍率の公開、局所 EV の時間履歴(L3-1 で必要と分かった場合に設計から)、Fusion 系、照度ベースの測光、動的プリ露出、出力解像度でのグリッド生成、
UI / HUD の扱い(SceneOverlay / EditorHud は `AfterOutput` = Tonemap の後なので初期版は影響を受けない)。

## 4. ユーザーに決めてほしいこと
1. ピボット(D1): 露出由来にして「均一画像でも明るさが変わる」ことを受け入れるか(提案: 受け入れる。画面平均は時間方向に不安定)。
2. 既定値(D5): contrast 0.5 / 上限 ±2 EV(strength は 0 なので既存の見た目は変わらない)。推奨プリセットは L3 の画像を見てから。
3. 診断球の表示中とプレビュー / サムネイルで無効にすること(D5)。
