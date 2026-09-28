# 川の水面(River)— スプライン帯メッシュ + 川専用の水シェーディング

起草 2026-09-27。ProceduralLandscape.md §13(地形フィーチャー: 道・川)の川の**水面**を担う。地形の掘り込み(川底・土手)は
§13.1〜13.2 の `TerrainSplineComponent`(kind = River)が地形の Splines 層として cook し、ここはその上に乗る**水**だけを扱う。
海(Ocean.md)とは別の束: 海は FFT の無限平面・世界に 1 つ、川は有限の帯・流れがある・複数ある。ただしライティング
(屈折・吸収・SSR・IBL/プローブ・太陽の異方性 GGX・CSM/雲影・ローカルライト・大気/霧・泡の合成)は海と**同じ関数**
(`WaterMaterial.ShadeOceanWater`)を使う = AAA の単層水(SLW)の見た目を川にもそのまま出す。実装を 2 つ持たない。

## 1. 参照(概念のみ。§10 GPL/UE 引用禁止に従い実装は独自)
- Horizon Zero Dawn / Forbidden West: 川は流向マップ(flow map)で法線テクスチャを 2 位相で流し、岸と急流に泡、深さで色。
- UE Water(WaterBodyRiver): スプラインから帯メッシュ + 速度/深さを頂点色で持ち、SLW マテリアルで屈折/吸収/泡。
- Valve(Vlachos 2010): 2 位相の流向テクスチャ流し(位相をずらした 2 枚をブレンドしてリセットを隠す)= 業界標準。

## 2. 決定(設計の核)
1. **形 = スプラインの帯メッシュ**(`RiverFeature::BuildRibbon`)。中心線を `sampleSpacing`(≥ 0.5 m)で折れ線にし、各断面を
   右ベクトル `right = (flow.z, 0, −flow.x)` へ `±waterHalfWidth` で 9 頂点(8 分割)。**水面は断面で水平**(y は中心線の値)。
   `y = 川底(物理高さ = 地形 cook の結果) + depth − surfaceDrop`。`waterHalfWidth = halfWidth + shoulder × saturate((depth − drop) /
   (depth + bankHeight)) + 0.1 m`(法肩の斜面と水面の交線 + 岸に少し潜る)。制御点の幅倍率(`_pointWidthScale`)は同期と同じ補間。
   頂点: normal = +Y、uv = (across −1..1, 中心線からの距離 m)、tangent = (flow, 1)= **流向を頂点で運ぶ**(PS は補間値を正規化)。
2. **高さの真実は地形の物理高さ**(`TerrainHeightSampler` = 編集セッションが書き戻す場)。スプラインの Y ではない(地形に沿う既定)。
   地形が変わったら(ブラシ / セクタ差分 / 侵食 / 再 cook)`TerrainBrushSubsystem` が River の `TerrainSplineComponent` を
   `MarkChanged` → binder が帯を作り直す。cook の product 差し替え(Reloaded)も同じ。
3. **描画 = 水パス(WaterNode)の Water packet**。`MeshFeature::AcquireMesh` に `water = true + forwardPipeline = 川 PS` の結線で積む
   (海のノードと同じ経路: 深度 + velocity を書く準不透明・不透明シーンのコピー(屈折)・Hi-Z SSR・b2 のライティング定数)。
   海が無くても川があればシーンコピー/forward 入力を作る(`WaterNode::PrepareView`)。
4. **シェーディング = 海と同じ `ShadeOceanWater`** に、川専用の表面評価(`ZnShaders.Shading.RiverWater`)を差し込む。
   海の `OceanSurfaceSample`(法線・泡 coverage・傾き分散…)を川が作る: FFT は使わない。
   - **流向マップ 2 位相**: 流向 F(頂点)・流速 v(パラメータ)で世界 XZ を `p_i = p − F·v·phase_i / cycle`(i = 0, 1。位相差 0.5)へ
     移流し、手続きさざ波法線(方向つき正弦 3 オクターブ + 値ノイズの勾配。流向に沿って細長い)を 2 枚評価して `|1 − 2·phase|` で
     ブレンド(リセットが見えない)。テクスチャ資産に依存しない(Foam Mask 等のグラフ差し込みは §6)。
   - **泡** = 岸(across の |u| が 1 − foamBankWidth を超える帯)+ 急流(流速 > 1.5 m/s で全面)を、移流する値ノイズで千切る。
     `coverage` へ入れて海と同じ拡散層合成(`foamColor`)。水面直下の白濁(`submerged`)は coverage × 0.5。
   - **異方性 GGX の接線 = 流向**(`ShadeOceanWater` に接線方向を渡す overload。海は風向)= 太陽の道が流れに沿って伸びる。
   - 遠景は法線の強さを距離で落とし(200 m で 0)、落とした分を `slopeVariance` へ(海の未解像傾き分散と同じ口 = 粗くなる)。
   - 深さ吸収・屈折・SSS は海のまま(パラメータは川のもの)。`crest`(波頭)は 0.5 固定(平均)。
5. **パラメータは `TerrainSplineComponent` の川欄**(`_waterSurface` / `_surfaceDrop` / `_flowSpeed` / `_waterColorRGB` /
   `_waterRoughness` / `_absorptionRGB` / `_rippleScale` / `_rippleStrength` / `_foamBankWidth` / `_foamStrength`)。
   マテリアルグラフ(SingleLayerWater)の差し込みは §6。1 つの Entity の複数 River は各自の帯。
6. **GPU レイアウト** = 海と同じ params バッファ形式: 先頭 544B `OceanShadingHeader`(forward 入力。FFT の SRV は無効)+
   `RiverParams`(64B)× 64 本。スロットブロックは `OceanSlotParams` と同レイアウトで magic = **'RIVR'**(0x52564952)。
   海の PS に川スロットが来ても / 川の PS に海スロットが来ても診断マゼンタ(誤バインド検出)。

## 3. 実装
| 場所 | 役割 |
|---|---|
| `Engine/Shaders/Private/ZnShaders/Shading/RiverWater.slang` | `RiverParams` / `EvaluateRiverSurface`(流向 2 位相・手続きさざ波・泡)/ `ShadeRiver` |
| `Engine/Shaders/Private/Passes/RiverForward.slang` | `VsRiverWater`(= `OceanWaterVertexStage`)/ `PsRiverForward`(magic 'RIVR' → ヘッダ + RiverParams → `ShadeOceanWater`)|
| `WaterMaterial.slang` | `ShadeOceanWater(..., float2 anisoDirXZ)` overload(旧署名は header の風向で呼ぶ)|
| `ZnRenderer/RiverFeature.h/.cpp` | `RiverSettings` / `RiverRibbonSample` / `BuildRibbon`(純関数)/ `Acquire/SetRibbon/SetSettings/SetSelected/Release` / `SetForwardInputs` / `UploadParams`(グラフごと) |
| `RenderScene` | `GetRiverFeature()`。`WaterNode::PrepareView` が forward 入力 + UploadParams、シーンコピーは海 or 川があれば作る |
| `RenderIntegration/Binders/RiverBinder.cpp` | `TerrainSplineComponent`(River・`_waterSurface`)→ 同 Entity の `SplineComponent` + World の最初の地形 → 帯 → feature |
| `EditorRuntime/TerrainBrushSubsystem` | 物理高さの書き戻し(ストローク終了 / base 補正 / 侵食)の後に River を `MarkChanged` |
| cvar | `r.River`(0/1)|

## 4. 検証
- `Zen-RendererTests.exe --gtest_filter=RiverFeature*`: `BuildRibbon`(頂点数 = 断面 × 9・断面は水平・右ベクトルは流向に直交・
  index の巻きが +Y)/ 実 GPU で Acquire → UploadParams → グラフ実行が検証エラーなし。
- 実機(2026-09-27): PL_TerrainBaseline に `Terrain.AddRiverSpline` → binder ログ `River: sections=49 terrain=1 sampler=1 y0=33.34`
  → セクタ差分で川底が掘れた後 `y0=32.34`(= −depth 1 + drop 0.15 … 表示は bed + 0.85)。スクリーンショットで掘れた溝の中に青緑の水面
  (さざ波・屈折の濁り)が乗る。帯は地形に沿って登り坂も上がる(§5 の制限)。`r.Ocean.DebugView` は海用なので川には効かない(川の debug は §6)。
  未確認: 泡の見え方の調整・遠景のフェード・複数ペイン。

## 5. 制限(v1)
- 水面高さは中心線ごと(横に水平)。蛇行の外側で高くなる等の物理はない。滝(急落)は帯が地形に沿って折れるだけ。
- 流速は川ごとに 1 つ。勾配/幅からの流速分布・流向マップの塗り(WorldData Flow 属性 §13.11 との合成)は次。
- 川同士 / 川と海の合流は帯が重なるだけ(ブレンドなし)。ピッキング不可(水パスは Picking より後。海と同じ)。
- 物理(浮力・水面高さ API)なし。RT 反射なし(海と同じ)。

## 6. 次
1. **マテリアル差し込み**: `RiverWaterPixelStage<M : IWaterMaterial>`(海の `OceanWaterPixelStage` と同形)= SLW グラフを川にも。
   Water Info ノードに流向/流速/岸距離を足す。
2. 流向マップ = §13.11 の Flow 属性(Vector2)を頂点流向とブレンド(塗った渦・逆流)。流速 = 勾配 × 幅から。
3. 岸の泡に DistanceWater(WorldData)を使う(帯の外の浅瀬・海との合流)。水しぶき(EffectSystem のエミッタを急流へ)。
4. デバッグ表示(流向 / 泡 / 深さ)と `r.River.*` の計測用無効化。
