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
- GDC 2023 LIGHTSPEED STUDIOS「Photon Water System」(Mao / Wu): flow map を浅水方程式の格子ボルツマン法(LBM-SWE)で
  オフライン焼き(曲がりの渦・障害物の後ろの渦・深い所は遅い)+ 格子泡(空気の巻き込み = 流速差 / 砕け = 水面勾配を
  clamp 関数で生成 → 拡散 → 移流)。§7 はこの 2 つを Zen の川へ入れたもの。式は Zhou『Lattice Boltzmann Methods for
  Shallow Water Flows』(2004)から起こした(講演スライドのコードは重み表と移流の符号に食い違いがあるので写さない)。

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
   - **流向マップ 2 位相**: 流速ベクトル V(§7 の焼いた流れ。焼けていない所は頂点の流向 × 流速)で世界 XZ を `p_i = p − V·phase_i·cycle`(i = 0, 1。位相差 0.5)へ
     移流し、手続きさざ波法線(方向つき正弦 3 オクターブ + 値ノイズの勾配。流向に沿って細長い)を 2 枚評価して `|1 − 2·phase|` で
     ブレンド(リセットが見えない)。テクスチャ資産に依存しない(Foam Mask 等のグラフ差し込みは §6)。
   - **泡** = §7 の焼いた泡(焼けていない所は岸 = across の |u| が 1 − foamBankWidth を超える帯)+ 急流(その点の流速 > 1.5 m/s)を、移流する値ノイズで千切る。
     `coverage` へ入れて海と同じ拡散層合成(`foamColor`)。水面直下の白濁(`submerged`)は coverage × 0.5。
   - **異方性 GGX の接線 = 流向**(`ShadeOceanWater` に接線方向を渡す overload。海は風向)= 太陽の道が流れに沿って伸びる。
   - 遠景は法線の強さを距離で落とし(200 m で 0)、落とした分を `slopeVariance` へ(海の未解像傾き分散と同じ口 = 粗くなる)。
   - 深さ吸収・屈折・SSS は海のまま(パラメータは川のもの)。`crest`(波頭)は 0.5 固定(平均)。
5. **パラメータは `TerrainSplineComponent` の川欄**(`_waterSurface` / `_surfaceDrop` / `_flowSpeed` / `_waterColorRGB` /
   `_waterRoughness` / `_absorptionRGB` / `_rippleScale` / `_rippleStrength` / `_foamBankWidth` / `_foamStrength`)。
   マテリアルグラフ(SingleLayerWater)の差し込みは §6。1 つの Entity の複数 River は各自の帯。
6. **GPU レイアウト** = 海と同じ params バッファ形式: 先頭 544B `OceanShadingHeader`(forward 入力。FFT の SRV は無効)+
   `RiverParams`(80B。§7 の流れテクスチャの SRV と座標変換・debugView を含む)× 64 本。スロットブロックは `OceanSlotParams` と同レイアウトで magic = **'RIVR'**(0x52564952)。
   海の PS に川スロットが来ても / 川の PS に海スロットが来ても診断マゼンタ(誤バインド検出)。

## 3. 実装
| 場所 | 役割 |
|---|---|
| `Engine/Shaders/Private/ZnShaders/Shading/RiverWater.slang` | `RiverParams` / `SampleRiverFlow`(§7 の焼いた流れ)/ `RiverFoamSource` / `RiverDebugColor` / `EvaluateRiverSurface`(流向 2 位相・手続きさざ波・泡) |
| `Engine/Shaders/Private/Passes/RiverForward.slang` | `VsRiverWater`(= `OceanWaterVertexStage`)/ `PsRiverForward`(magic 'RIVR' → ヘッダ + RiverParams → `ShadeOceanWater`)|
| `WaterMaterial.slang` | `ShadeOceanWater(..., float2 anisoDirXZ)` overload(旧署名は header の風向で呼ぶ)|
| `ZnRenderer/RiverFeature.h/.cpp` | `RiverSettings` / `RiverRibbonSample` / `BuildRibbon`(純関数)/ `Acquire/SetRibbon/SetSettings/SetSelected/Release` / `SetForwardInputs` / `UploadParams`(グラフごと。完了した焼きをテクスチャにする)/ 焼きのジョブ管理(§7) |
| `ZnRenderer/RiverFlowBake.h` + `Features/RiverFlowBake.cpp` | §7 の純関数: `PlanRiverFlowDomain` / `SolveRiverFlow`(LBM-SWE + 格子泡)/ `ResampleRiverFlow` / `SampleRiverFlow` |
| `RenderScene` | `GetRiverFeature()`。`WaterNode::PrepareView` が forward 入力 + UploadParams、シーンコピーは海 or 川があれば作る |
| `RenderIntegration/Binders/RiverBinder.cpp` | `TerrainSplineComponent`(River・`_waterSurface`)→ 同 Entity の `SplineComponent` + World の最初の地形 → 帯 + 焼きの格子(川底 = 物理高さ)→ feature |
| `EditorRuntime/TerrainBrushSubsystem` | 物理高さの書き戻し(ストローク終了 / base 補正 / 侵食)の後に River を `MarkChanged` |
| cvar | `r.River`(0/1)/ `r.River.FlowBake`(0 = 焼いた流れを使わない・比較用)/ `r.River.DebugView`(1 流れ / 2 泡の元 / 3 焼きの被覆)|
| `Entry/EngineLoop` | `RiverFeature::SetTaskSystem`(焼きをワーカーへ)|

## 4. 検証
- `Zen-RendererTests.exe --gtest_filter=RiverFeature*`: `BuildRibbon`(頂点数 = 断面 × 9・断面は水平・右ベクトルは流向に直交・
  index の巻きが +Y)/ 実 GPU で Acquire → UploadParams → グラフ実行が検証エラーなし。
- 実機(2026-09-27): PL_TerrainBaseline に `Terrain.AddRiverSpline` → binder ログ `River: sections=49 terrain=1 sampler=1 y0=33.34`
  → セクタ差分で川底が掘れた後 `y0=32.34`(= −depth 1 + drop 0.15 … 表示は bed + 0.85)。スクリーンショットで掘れた溝の中に青緑の水面
  (さざ波・屈折の濁り)が乗る。帯は地形に沿って登り坂も上がる(§5 の制限)。`r.Ocean.DebugView` は海用なので川には効かない(川の debug は §6)。
  未確認: 泡の見え方の調整・遠景のフェード・複数ペイン。

## 5. 制限(v1)
- 水面高さは中心線ごと(横に水平)。蛇行の外側で高くなる等の物理はない。滝(急落)は帯が地形に沿って折れるだけ。
- 流速の分布は §7 の焼き(形と川底から)。流向マップの塗り(WorldData Flow 属性 §13.11 との合成)は次。
- 川同士 / 川と海の合流は帯が重なるだけ(ブレンドなし)。ピッキング不可(水パスは Picking より後。海と同じ)。
- 物理(浮力・水面高さ API)なし。RT 反射なし(海と同じ)。

## 6. 次
1. **マテリアル差し込み**: `RiverWaterPixelStage<M : IWaterMaterial>`(海の `OceanWaterPixelStage` と同形)= SLW グラフを川にも。
   Water Info ノードに流向/流速/岸距離を足す。
2. 塗った流向(§13.11 の Flow 属性)を焼きの入力に(流入の向き・局所の駆動力として LBM に渡す = 講演の「局所モディファイア」)。
3. 岸の泡に DistanceWater(WorldData)を使う(帯の外の浅瀬・海との合流)。水しぶき(EffectSystem のエミッタを急流へ)。
4. ~~デバッグ表示(流向 / 泡)~~ = §7 で実装(`r.River.DebugView`)。深さの表示と計測用の無効化は未。
5. 焼きの保存(今は同期のたびにワーカーで焼き直す。指紋が同じなら焼かない)。大きな川の常時表示が要るなら指紋をキーに派生キャッシュへ。
6. 障害物にメッシュ(岩の StaticMesh)を含める(今は地形の高さだけ = 岩は地形で盛る)。物理クエリの下向きレイで川底を取る。

## 7. 流れと泡の焼き込み(2026-09-29 実装)= GDC 2023 Photon Water の LBM-SWE flow map + 格子泡
**問題**: 流れは中心線の向き × 川ごとの一定流速だった = 曲がりでも障害物の後ろでも同じ速さ・同じ向き。泡は岸の帯と一定流速の
急流判定だけ = 形に関係なく一様。

**構造**(`ZnRenderer/RiverFlowBake.h`。I/O なしの純関数 3 つ + feature のジョブ管理):
1. **格子を張る**(`PlanRiverFlowDomain`・メインスレッド): 帯の断面列から世界 XZ の疎格子(16×16 タイル・格子幅 = 最大の水面幅 / 16、
   0.25〜4 m・流体の上限 16384 セルを超えたら粗く)。帯の区画(断面 k と k+1 の四辺形)の双一次写像の逆で、中の各セルに
   水面高さ・中心線の距離・中心線の向きを与える(描画の帯と同じ写像)。**川底は binder が埋める** = 地形の物理高さ
   (`TerrainHeightSampler`。無ければ中心の水深で一様)。岸の斜面が水面より上 / 水深 < 5 cm のセル = 固体 = 地形で盛った岩が障害物になる。
2. **解く**(`SolveRiverFlow`・ワーカー): 浅水方程式の LBM(D2Q9 + BGK、Zhou 2004 の平衡分布、川底勾配と底面摩擦は中心評価の外力)。
   - **伸ばした座標**: 水面を縦断方向に平らとみなす(川底 = −静水深)。実際の落差は描画の帯が持つ = 急勾配の帯でも発散しない。
     失った水面勾配の代わりに中心線方向の駆動力 g·S を足し、S は上流半分と下流半分の平均水面差が 0 になるよう積分で決める
     (これが無いと、摩擦に見合う水頭が上流に溜まって全体が傾き、砕けの泡が一様に出る)。
   - 境界: 上流端 = 流速・水深固定(水深が浅いほど遅い √(h/hmax))、下流端 = 水深固定・流速はそのまま、岸 = 半格子 bounce-back(滑りなし)。
     フルード数 < 0.9 と格子音速で流速を clamp(講演の安定化)。発散したセルは静水へ戻して数え、流体セル数を超えたら `unstable`。
   - 格子単位: 水深 / セル幅(水平と同じ長さの単位)、流入速度 0.12、最深部のフルード数 0.3 から g を決める。τ = 0.515
     (障害物 3 m・幅 10 m の川で逆流域が出る粘性。τ 0.53 では消えた)。ステップ数 = 10 川幅ぶん流す時間(400〜4000)。
   - **出力は後半の時間平均**: 起動時の過渡で立つ重力波(スロッシング)は摩擦が小さく残る。平均すれば往復する波は消え、
     曲がりの片勾配・障害物の前の盛り上がりのような定常の形だけ残る。流速は内部の平均流速で正規化(平均 ≈ 1 = `_flowSpeed` が平均流速)。
3. **泡**(平均場の上で。講演の格子泡): 生成 = clamp(空気の巻き込み = 流速勾配 |∇U| [正規化流速/m]、0.6〜2.0)+
   clamp(砕け = 水面勾配、0.05〜0.2)。生成は 3×3 でならした平均場で測る(低粘性の LBM に残る 2 セル周期の定常な縞が
   せん断として水路じゅうに泡を出すため。出力の流れはならさない = 障害物の後ろの数セルの逆流が消える)。
   上流端 / 下流端の半川幅は生成しない(流入の Dirichlet 条件は傾いた川底で力が釣り合わず数セル内側まで乱れる)。
   → 平均流速で半減期を決めた減衰(3 川幅流れて 1/e)・2 m 流れて飽和する生成・拡散・セミラグランジュ移流を定常まで回す。
   講演は巻き込みに「面内の速度差」(∂u/∂x, ∂v/∂y)を使うが、岸のせん断を拾うため勾配の全成分にした。
4. **帯の座標へ写す**(`ResampleRiverFlow`): テクスチャ(RGBA32F・幅 = across 8〜64 列・高さ = 中心線の距離 / 格子幅 行)。
   値は **帯の向き基準**(along = 中心線方向・across = right 方向)で、流体の被覆 A で乗算済み(R = along·A / G = across·A /
   B = 泡·A / A)。帯の向き基準なので、川を動かしている最中に古いテクスチャを使っても向きが破綻しない。
5. **ジョブ**(`RiverFeature`): `SetRibbon(handle, samples, domain)` で入力の指紋(格子・水面・川底)が変われば、走っている焼きを
   取り消して(32 ステップごとに見る)新しい焼きをワーカーへ(`SetTaskSystem`。無ければ同期)。完了は `UploadParams` が拾い、
   テクスチャを作って `RiverParams.flowSrv` へ。焼けるまでは前のテクスチャ(無ければ解析の流れ)で描く。
6. **PS**(`RiverWater.slang`): `SampleRiverFlow` = 被覆で解析の流れ(中心線方向に 1)と混ぜた帯の向き基準の流速 × `_flowSpeed`
   → 世界 XZ の流速ベクトル。2 位相の移流・さざ波の向き・異方性 GGX の接線・急流判定(その点の速さ)がこれを使う。
   泡の元 = 焼いた泡 × 1.2 + (1 − 被覆) × 岸の帯 × 1.2 + 急流 × 0.6。

**計測**: Profile で 3000 セル × 1333 ステップ ≈ 0.2 s、Debug は約 10 倍(実機 Debug 1.7〜2.5 s・ワーカー)。上限 16384 セル ×
4000 ステップ ≈ Profile 3〜4 s(Debug はその 10 倍 = ワーカーで焼くので描画は止まらない)。

**検証**: `Zen-RendererTests.exe --gtest_filter=River*`(13 本): 格子の張り方(帯の中だけ・指紋)/ セル上限で粗く /
直線水路(下流へ・岸が遅い・泡なし)/ 島(後ろに逆流・両脇が速い・後流に泡)/ 曲がり(流れが中心線に沿う)/ 帯の座標への写し /
凸凹の川底の静水(水面勾配が砕けに届かない)/ 凸凹 + 傾きの流れ・曲がり + 水面勾配 + 凸凹(泡が一部だけ)/ 取り消し /
実 GPU で焼き → テクスチャ → グラフ実行が検証エラーなし。`RIVER_FLOW_DUMP=1` で流れ・泡・生成の内訳を文字で描く。
実機(2026-09-29・PL_TerrainBaseline に S 字の川 `terrain.spline river`): ワーカーで焼けてログ
`River flow bake: 3382 cells x 1333 steps -> 17x225`、`r.River.DebugView 1` で曲がりの外側が速く制御点付近の岸に逆流、
被覆は帯の中で 1。泡は最初のしきい値(砕け 0.004)では水路じゅうが白くなった → 上の時間平均・生成のならし・しきい値へ直した。
**直した後の実機目視は未**(同時に進んでいた地形 product の変更で地形が壊れた状態になり、実地形で撮れなかった。
直した後の値は実地形を模したテスト `SlopedBendOnRoughTerrainFoamsOnlyInPlaces` で確認)。
