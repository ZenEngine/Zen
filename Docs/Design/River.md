# 川の水面(River)— スプライン帯メッシュ + 川専用の水シェーディング

起草 2026-09-27。ProceduralLandscape.md §13(地形フィーチャー: 道・川)の川の**水面**を担う。地形の掘り込み(川底・土手)は
§13.1〜13.2 の `TerrainSplineComponent`(kind = River)が地形の Splines 層として cook し、ここはその上に乗る**水**だけを扱う。
海(Ocean.md)とは別の束: 海は FFT の無限平面・世界に 1 つ、川は有限の帯・流れがある・複数ある。ただしライティング
(屈折・吸収・SSR・IBL/プローブ・太陽の異方性 GGX・CSM/雲影・ローカルライト・大気/霧・泡の合成)は海と**同じ関数**
(`WaterMaterial.ShadeWater`)を使う = AAA の単層水(SLW)の見た目を川にもそのまま出す。実装を 2 つ持たない。
環境光(GI プローブ → 空 SH → 0。水専用の定数は無い)も海と同じ(Ocean.md の「環境光(2026-10-02)」)。岸の濡れ膜の鏡面
(`WaterWetFilmSpecular`)は空のプリフィルタ、無ければ 0。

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
   右ベクトル `right = (flow.z, 0, −flow.x)` へ `±waterHalfWidth` で 17 頂点(16 分割。§8 の FBM 波の長い波長で頂点を変位させる密度)。**水面は断面で水平**(y は中心線の値)。
   `y = 川底(物理高さ = 地形 cook の結果) + depth − surfaceDrop`。`waterHalfWidth = halfWidth + shoulder × saturate((depth − drop) /
   (depth + bankHeight)) + 0.1 m`(法肩の斜面と水面の交線 + 岸に少し潜る)。制御点の幅倍率(`_pointWidthScale`)は同期と同じ補間。
   頂点: normal = +Y、uv = (across −1..1, 中心線からの距離 m)、tangent = (flow, 1)= **流向を頂点で運ぶ**(PS は補間値を正規化)。
2. **高さの真実は地形の物理高さ**(`TerrainHeightSampler` = 編集セッションが書き戻す場)。スプラインの Y ではない(地形に沿う既定)。
   地形が変わったら(ブラシ / セクタ差分 / 侵食 / 再 cook)`TerrainBrushSubsystem` が River の `TerrainSplineComponent` を
   `MarkChanged` → binder が帯を作り直す。cook の product 差し替え(Reloaded)も同じ。
3. **描画 = 水パス(WaterNode)の Water packet**。`MeshFeature::AcquireMesh` に `water = true + forwardPipeline = 川 PS` の結線で積む
   (海のノードと同じ経路: 深度 + velocity を書く準不透明・不透明シーンのコピー(屈折)・Hi-Z SSR・b2 のライティング定数)。
   海が無くても川があればシーンコピー/forward 入力を作る(`WaterNode::PrepareView`)。
4. **シェーディング = 海と同じ `ShadeWater`** に、川専用の表面評価(`ZnShaders.Shading.RiverWater`)を差し込む。
   海の `WaterSurfaceSample`(法線・泡 coverage・傾き分散…)を川が作る: FFT は使わない。
   - **flow map 2 位相**: 流速ベクトル V(§7 の焼いた流れ。焼けていない所は頂点の流向 × 流速)で世界 XZ を `p_i = p − V·phase_i·cycle`(i = 0, 1。位相差 0.5)へ
     移流し、§8 の FBM 波を 2 枚評価して `|1 − 2·phase|` でブレンド(リセットが見えない)。
   - **泡** = §7 の焼いた泡(場所)× 流れのエネルギー(量)+ 焼けていない所の岸の帯 + 急流を、flow map で流す泡テクスチャで千切る(§8)。
     `coverage` へ入れて海と同じ拡散層合成(`foamColor`)。水面直下の白濁(`submerged`)は coverage × 0.5 + φ × 0.15。
   - **異方性 GGX の接線 = 流向**(`ShadeWater` に接線方向を渡す overload。海は風向)= 太陽の道が流れに沿って伸びる。
   - 画素で解像できない FBM のオクターブ(波長 < 画素の足跡 × 2)は落とし、落とした分を `slopeVariance` へ(海の未解像傾き分散と同じ口 = 粗くなる)。
   - 深さ吸収・屈折・SSS は海のまま(パラメータは川のもの)。`crest`(波頭)は 0.5 固定(平均)。
5. **パラメータは `TerrainSplineComponent` の川欄**(`_waterSurface` / `_surfaceDrop` / `_flowSpeed` / `_waterColorRGB` /
   `_waterRoughness` / `_absorptionRGB` / `_rippleScale` / `_rippleStrength` / `_foamBankWidth` / `_foamStrength`)。
   マテリアルグラフ(SingleLayerWater)の差し込みは §6。1 つの Entity の複数 River は各自の帯。
6. **GPU レイアウト** = 海と同じ params バッファ形式: 先頭 544B `WaterShadingHeader`(forward 入力。FFT の SRV は無効)+
   `RiverParams`(112B。§7 の流れ・水面の盛り上がりテクスチャの SRV と座標変換・debugView・§8 の泡テクスチャと頂点間隔・計測用フラグ)× 64 本。スロットブロックは `WaterSlotParams` と同レイアウトで magic = **'RIVR'**(0x52564952)。
   海の PS に川スロットが来ても / 川の PS に海スロットが来ても診断マゼンタ(誤バインド検出)。

## 3. 実装
| 場所 | 役割 |
|---|---|
| `Engine/Shaders/Private/ZnShaders/Shading/RiverWater.slang` | `RiverParams` / `SampleRiverFlow`(§7 の焼いた流れ)/ `RiverAdvect`(flow map 2 位相)/ `RiverFbmFromFlow` + `EvaluateRiverFbm`(§8 の FBM 波)/ `RiverFbmDisplacement`(頂点変位)/ `RiverFoamSource` + 泡テクスチャ / `RiverDebugColor` / `EvaluateRiverSurface` |
| `Engine/Shaders/Private/Passes/RiverForward.slang` | `VsRiverWater`(`WaterVertexStage` + `RiverFbmDisplacement`。magic が川でなければ変位なし)/ `PsRiverForward`(magic 'RIVR' → ヘッダ + RiverParams → `ShadeWater`)|
| `WaterMaterial.slang` / `WaterShading.slang` | 水(海・川)共有: `WaterVertexStage<D : IWaterVertexDisplacement>`(頂点変位の差し込み口)・`ShadeWater(..., float2 anisoDirXZ)` overload(旧署名は header の風向で呼ぶ)・`WaterShadingHeader` / `WaterSurfaceSample`。C++ は `ZnRenderer/WaterShading.h`。海と共有するものは Water*、海専用だけ Ocean*(2026-09-29 改名)|
| `ZnRenderer/RiverFeature.h/.cpp` | `RiverSettings` / `RiverRibbonSample` / `BuildRibbon`(純関数)/ `GenerateFoamPattern`(§8 の泡テクスチャ・純関数)/ `Acquire/SetRibbon/SetSettings/SetSelected/Release` / `SetForwardInputs` / `UploadParams`(グラフごと。完了した焼きをテクスチャにする)/ 焼きのジョブ管理(§7) |
| `ZnRenderer/RiverFlowBake.h` + `Features/RiverFlowBake.cpp` | §7 の純関数: `PlanRiverFlowDomain` / `SolveRiverFlow`(LBM-SWE + 格子泡)/ `ResampleRiverFlow` / `SampleRiverFlow` / `Save/LoadRiverFlowDomain`(診断) |
| `RenderScene` | `GetRiverFeature()`。`WaterNode::PrepareView` が forward 入力 + UploadParams、シーンコピーは海 or 川があれば作る |
| `RenderIntegration/Binders/RiverBinder.cpp` | `TerrainSplineComponent`(River・`_waterSurface`)→ 同 Entity の `SplineComponent` + World の最初の地形 → 帯 + 焼きの格子(川底 = 物理高さ)→ feature |
| `EditorRuntime/TerrainBrushSubsystem` | 物理高さの書き戻し(ストローク終了 / base 補正 / 侵食)の後に River を `MarkChanged` |
| cvar / コマンド | `r.River`(0/1)/ `r.River.FlowBake`(0 = 焼いた流れを使わない・比較用)/ `r.River.DebugView`(1 流れ / 2 泡の濃度 φ / 3 焼きの被覆 / 4 乱れ = FBM の穏やか↔急流 / 5 水面の盛り上がり)/ `r.River.ProfileDisable`(計測用: 1 FBM / 2 泡テクスチャ / 4 頂点変位 / 8 焼いた流れ)/ `r.River.DumpFlowDomain <path|off>`(焼きの入力を焼きのたびにファイルへ = 実地形をテストで再現)|
| `Entry/EngineLoop` | `RiverFeature::SetTaskSystem`(焼きをワーカーへ)|

## 4. 検証
- `Zen-RendererTests.exe --gtest_filter=RiverFeature*`: `BuildRibbon`(頂点数 = 断面 × 17・断面は水平・右ベクトルは流向に直交・
  index の巻きが +Y)/ 実 GPU で Acquire → UploadParams → グラフ実行が検証エラーなし。
- 実機(2026-09-27): PL_TerrainBaseline に `Terrain.AddRiverSpline` → binder ログ `River: sections=49 terrain=1 sampler=1 y0=33.34`
  → セクタ差分で川底が掘れた後 `y0=32.34`(= −depth 1 + drop 0.15 … 表示は bed + 0.85)。スクリーンショットで掘れた溝の中に青緑の水面
  (さざ波・屈折の濁り)が乗る。帯は地形に沿って登り坂も上がる(§5 の制限)。`r.Ocean.DebugView` は海用なので川には効かない(川の debug は §6)。
  未確認: 泡の見え方の調整・遠景のフェード・複数ペイン。

## 5. 制限(v1)
- 水面高さは中心線ごと(横に水平)+ 焼いた盛り上がり(§8。±0.3 m に抑えている = 蛇行の外側の片勾配は控えめ)。滝・段差は §13(見た目だけ。落水の放物線・跳水の段は無い)。
- 流速の分布は §7 の焼き(形と川底から)。流向マップの塗り(WorldData Flow 属性 §13.11 との合成)は次。
- 川同士の合流は §13(流れ込む側の端を沈める + 白波)。川と海 / 湖の合流は無い。ピッキング不可(水パスは Picking より後。海と同じ)。
- 物理(浮力・水面高さ API)なし。RT 反射なし(海と同じ)。

## 6. 次
1. **マテリアル差し込み**: `RiverWaterPixelStage<M : IWaterMaterial>`(海の `OceanWaterPixelStage` と同形)= SLW グラフを川にも。
   Water Info ノードに流向/流速/岸距離を足す。
2. 塗った流向(§13.11 の Flow 属性)を焼きの入力に(流入の向き・局所の駆動力として LBM に渡す = 講演の「局所モディファイア」)。
3. ~~岸の泡~~ = §10(水厚で水際の泡の線)。海との合流の泡に DistanceWater(WorldData)。水しぶき(EffectSystem のエミッタを急流へ)。
4. ~~デバッグ表示(流向 / 泡)~~ = §7 で実装(`r.River.DebugView`)。深さの表示と計測用の無効化は未。
5. 焼きの保存(今は同期のたびにワーカーで焼き直す。指紋が同じなら焼かない)。大きな川の常時表示が要るなら指紋をキーに派生キャッシュへ。
6. ~~障害物にメッシュ~~ = §12(コライダーを物理クエリの下向きレイで川底へ)。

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
3. **泡**(平均場の上で。講演の格子泡)= 泡の**場所**: 生成 = clamp(空気の巻き込み、0.3〜1.0 正規化流速/m)+
   clamp(砕け = 水面勾配、0.05〜0.15)。空気の巻き込みは講演の「面内の速度差」(∂u/∂x, ∂v/∂y)を**流れの枠**で測る =
   流れ方向の加減速 d·(J d) と横の収束・発散 n·(J n)(J = ∇U)。せん断(横に速さが変わるだけ)は入れない:
   最初は |∇U| の全成分にしたが、実地形では法肩で岸のせん断が川じゅうに立ち、泡が全面に出た(実機で踏んだ)。
   生成は 3×3 でならした平均場で測る(低粘性の LBM に残る 2 セル周期の定常な縞。ならさないと実地形で泡が 8 割のセルを覆った。
   出力の流れはならさない = 障害物の後ろの数セルの逆流が消える)。上流端 / 下流端の半川幅は生成しない
   (流入の Dirichlet 条件は傾いた川底で力が釣り合わず数セル内側まで乱れる)。
   → 平均流速で決めた減衰(1.5 川幅流れて 1/e)・2 m 流れて飽和する生成・拡散・セミラグランジュ移流を定常まで回す。
   泡の**量**は PS が実際の速さで決める(§7-6)= 焼きは流速を正規化しているので、ここで m/s のしきい値は持てない。
   しきい値は実地形の入力(`r.River.DumpFlowDomain` → テスト `RiverFlowBake.DumpedDomainFromRealTerrain` の候補比較)で決めた:
   急な S 字(曲率半径 ≈ 川幅 1.4 倍・剥離流あり)で泡の平均 0.24。平均流速の川で岩 1 つの後ろは薄い(0.03)。
4. **帯の座標へ写す**(`ResampleRiverFlow`): テクスチャ(RGBA32F・幅 = across 8〜64 列・高さ = 中心線の距離 / 格子幅 行)。
   値は **帯の向き基準**(along = 中心線方向・across = right 方向)で、流体の被覆 A で乗算済み(R = along·A / G = across·A /
   B = 泡·A / A)。帯の向き基準なので、川を動かしている最中に古いテクスチャを使っても向きが破綻しない。
5. **ジョブ**(`RiverFeature`): `SetRibbon(handle, samples, domain)` で入力の指紋(格子・水面・川底)が変われば、走っている焼きを
   取り消して(32 ステップごとに見る)新しい焼きをワーカーへ(`SetTaskSystem`。無ければ同期)。完了は `UploadParams` が拾い、
   テクスチャを作って `RiverParams.flowSrv` へ。焼けるまでは前のテクスチャ(無ければ解析の流れ)で描く。
6. **PS**(`RiverWater.slang`): `SampleRiverFlow` = 被覆で解析の流れ(中心線方向に 1)と混ぜた帯の向き基準の流速 × `_flowSpeed`
   → 世界 XZ の流速ベクトル。2 位相の移流・さざ波の向き・異方性 GGX の接線・急流判定(その点の速さ)がこれを使う。
   泡の濃度 φ = 焼いた泡 × 1.2 × エネルギー + (1 − 被覆) × 岸の帯 × 1.2 + 急流 × 0.6。エネルギー = (その点の速さ / 急流の閾値)²
   (講演の巻き込みのしきい値は m/s = 速い川ほど泡が多い)。

**修正(2026-09-29・泡が全面に出る)**: 緩い蛇行(曲率半径 34 m ≈ 川幅 3 倍)の実地形で泡の平均 0.34・逆流セル 18%・
**水際(水深 < 0.6 m)が芯より速い**(正規化流速 2.1 対 1.35)= 非物理。原因は 3 つ:
(a) 低粘性(τ 0.515)の浅水 LBM は曲がりの内側の浅瀬を最も速くし(自由渦)、その下流に長い逆流帯を作る。水際のセルはフルード数の上限に張り付いていた。
(b) ステップ数が川幅だけで決まり(10 川幅)、長い川(18 川幅)では下流が過渡のまま時間平均していた。
(c) 正規化が「中心線方向の成分の平均」= 逆流が多いほど芯が持ち上がり、PS の急流しきい値(1.5 m/s)を全域で越えた。
対処(`RiverFlowBakeSettings`): `shallowViscosity 0.1`(τ_i = τ + 0.1 × (1 − 静水深 / 最深)= 浅い所だけ粘性を足す。深い所の τ は据え置き =
岩の後ろの逆流は残る)・`transitLengths 1.5`(ステップ数の下限 = 全長を 1.5 回流す時間)・`normalizeBySpeed`(流速の大きさの平均で正規化)。
結果: 泡の平均 0.09・流速 p50 1.05 / max 2.55・水深が浅いほど遅い・上限に当たるセル 1.5% → 0.02%。River* 15 本は緑のまま。
τ を一律に上げる案(0.55)は障害物の後ろの逆流が消えるので不採用。`--cvars=r.River.DumpFlowDomain=<path>` で起動時の焼きから入力を落とし、
テスト exe の引数 `--river-domain-file=<path>` + `--river-flow-sweep`(設定の比較)/ `--river-flow-dump`(中心線基準の逆流の地図)で診断できる
(例: `Zen-RendererTests.exe --gtest_filter=RiverFlowBake.DumpedDomainFromRealTerrain --river-domain-file=<path> --river-flow-dump`)。

**計測**: Profile で 3000 セル × 1333 ステップ ≈ 0.2 s、Debug は約 10 倍(実機 Debug 1.7〜2.5 s・ワーカー)。上限 16384 セル ×
4000 ステップ ≈ Profile 3〜4 s(Debug はその 10 倍 = ワーカーで焼くので描画は止まらない)。

**検証**: `Zen-RendererTests.exe --gtest_filter=River*`(15 本 + 実地形の入力があれば `DumpedDomainFromRealTerrain`): 格子の張り方(帯の中だけ・指紋)/ セル上限で粗く /
直線水路(下流へ・岸が遅い・泡なし)/ 島(後ろに逆流・両脇が速い・後流に泡)/ 曲がり(流れが中心線に沿う)/ 帯の座標への写し /
凸凹の川底の静水(水面勾配が砕けに届かない)/ 凸凹 + 傾きの流れ・曲がり + 水面勾配 + 凸凹(泡が一部だけ)/ 取り消し /
実 GPU で焼き → テクスチャ → グラフ実行が検証エラーなし。テスト exe の引数 `--river-flow-dump` で流れ・泡・生成の内訳を文字で描く。
実機(2026-09-29・PL_TerrainBaseline に S 字の川 `terrain.spline river`): ワーカーで焼けてログ
`River flow bake: 3382 cells x 1333 steps -> 17x225`、`r.River.DebugView 1` で曲がりの外側が速く制御点付近の岸に逆流、
被覆は帯の中で 1。泡は最初のしきい値(砕け 0.004)では水路じゅうが白くなった → 時間平均・生成のならし・流れの枠の巻き込み・
エネルギーでの量へ直した。実機(同日・§8 と合わせて): 曲がりの速い芯と剥離の縁に泡の筋と斑、上流と岸の穏やかな所は青緑の水面。
`r.River.FlowBake 0` との比較で、焼きなしは平らな鏡面 + 岸の泡の帯だけ。

## 8. 講演に沿った水面(2026-09-29 実装)= FBM 波 + flow map + 泡テクスチャ + 変位
GDC 2023 Photon Water の水面の作り方(講演は法線テクスチャを使わない。変位から法線、泡だけテクスチャ):
1. **FBM 波**(`RiverFbmFromFlow` / `EvaluateRiverFbm`): 7 オクターブのグラディエントノイズ(5 次補間・解析微分・格子点の勾配はハッシュ 1 回で三角関数なし)。
   講演のパラメータ = 振幅・周波数(波長)・速さ(うねりの動き)。講演は水域ごとにマテリアル ID マップで引くが、川 1 本の中で
   変えたいので**その点の流れの乱れ**(`RiverTurbulence` = 速さ(急流の閾値の 0.6〜1.3 倍)と焼いた泡)で「穏やか ↔ 急流」を補間:
   第 1 オクターブの振幅 0.015 → 0.1 m・波長 4 → 3 m(頂点を変位させる長いうねり)・利得 0.5 → 0.58・尾根化 0 → 0.7(急流の尖った波頭)・
   うねりの動き 0.12 → 0.5 m/s・流れ方向の引き伸ばし 1.8 → 1.2。`_rippleStrength`(0.6 = 1 倍)と `_rippleScale` が倍率。
   オクターブごとに回転 + 別方向へゆっくり動かす(格子の向きを散らす)。
2. **flow map**: §7 の焼いた流れで 2 位相移流(`RiverAdvect`)。波全体が流れに乗る。
3. **法線は変位から**: 高さと同じ関数の解析勾配で法線(講演は画面空間の変位バッファから法線を作る。Zen は forward PS が画素ごとに
   同じ関数を評価するので画面空間プリパスは作らない)。画素の足跡 × 2 より短い波長のオクターブはノイズを引かず傾き分散へ(ちらつかない・遠景が軽い)。
4. **頂点の変位**(`RiverFbmDisplacement` → 水の共有 VS `WaterVertexStage<D : IWaterVertexDisplacement>`): 頂点間隔 × 3 より長い
   波長のオクターブだけ Y を変位(帯は 16 分割。画素の法線は全オクターブ = 変位した形と一致)+ 焼いた水面の盛り上がり(§8-6)。
   最初は第 1 オクターブが 2.4 m で頂点間隔(縦 1 m)の 4 倍に届かず、変位が実質ゼロだった → 波長を伸ばし下限を 3 倍に。velocity は前フレームにも同じ変位を
   足す = 波の動きの velocity は持たない(数 cm〜十数 cm で TAA の履歴を壊さない)。
5. **泡テクスチャ**(`RiverFeature::GenerateFoamPattern`・256²・R8・mip 付き・全川共有): 資産が無いので手続きで作る
   = 大きさの違う泡の穴(Worley 2 層・セルごとの半径・半数は穴なし)+ 泡と泡の間の膜 + 濃淡のまだら(値ノイズ)。継ぎ目なし。
   PS は flow map の 2 位相で流し(2 枚目は 90° 回してずらす)、φ を透明度に: coverage = saturate((φ − (1 − 模様) × 0.9) × 2.5)。
   1 枚 3 m(`kFoamTileMeters`)。
6. **焼いた水面の盛り上がり**(講演の焼いた Height map): LBM の平均水面から縦断方向の傾向(川幅ごとの平均)を引いた局所の形を
   η·g/U²(無次元 = 流速に依らない)で別テクスチャ(R32F・流れと同じ座標)へ。PS/VS は × 平均流速² / g で m にし ±0.3 m に抑えて
   頂点へ足す(曲がりの片勾配・障害物の前の盛り上がりと後ろの落ち込み)。傾向を引かないと伸ばした座標の残りの傾きで上流ほど
   1 m 近く高くなった。実地形の急な S 字・1 m/s で −0.5〜+0.33 m。見た目への効果は小さい(数 m で数十 cm の起伏)。
- 検証: `RiverFoamPattern.TilesSeamlesslyWithBubbleHolesAndPatches`(継ぎ目・穴と濃い所・決定的。テスト exe の引数 `--river-foam-dump=<pgm>` で目視)。
  実機 = §7 の最後。`r.River.DebugView 4` で乱れ(赤 = 急流側)。
- 残: 泡テクスチャの資産化(アーティストの模様に差し替え)・講演の変位パーティクル(波紋・航跡を変位バッファへ描く = EffectSystem の
  レンダラ)・水しぶき・マテリアル ID マップで水域ごとの FBM パラメータ(講演そのままの形。湖や川の区間ごと)。

## 9. 性能(2026-09-29 計測)
`Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=RiverPerformance.*`(Profile・検証レイヤ無効・構成を交互に 5 回・中央値)。
1080p・幅 24 m の直線の川・平均 1.5 m/s・焼き込みあり。Water パス = 帯のラスタ + 表面評価 + 水の共有シェーディング(屈折・SSR・IBL・影・大気)。

| 構成 | Water |
|---|---|
| 水平に見る | 0.53 ms |
| 真下(画面全面が川) | 1.09 ms |
| 真下・FBM を止める | 0.53 ms(= FBM 7 オクターブ × 2 位相 ≈ 0.55 ms) |
| 真下・泡テクスチャ / 頂点変位 / 焼いた流れの参照を止める | 差なし(誤差内) |
| 真下・川の要素を全部止める | 0.53 ms(= 水の共有シェーディングの分) |
| `r.River 0` | 0(帯メッシュを解放) |

海の水面(画面全面 0.98 ms・Ocean.md §5)と同じ水準。最適化: 解像できないオクターブはノイズを引かない(水平構図 0.63 → 0.53 ms)・
格子点の勾配のハッシュを 1 回にし三角関数をやめる(効果は小さい)。残る主項は近景の FBM の ALU = 次の手はノイズをテクスチャ
(勾配つき)から引く / 近景の 2 位相のうち重みの小さい方の細かいオクターブを省く。
`r.River 0` は当初、帯メッシュが水パスの描画リストに残り params だけが止まっていた(描かれ続けていた)→ `RiverFeature::SetEnabled` で解放に直した。

## 10. 岸まわり(2026-09-29 実装・実機確認済)
1. **水際の泡の線**(`RiverShoreFoam`): 画素の水厚(水面から背後の不透明面までの視線深度差 = 共有の `WaterThicknessAtPixel`)が
   0.3 m 未満で泡の濃度 φ に 0.7 × foamStrength を足す(水厚 0.03 m で最大)。泡テクスチャで千切れる = 岸に打ち寄せる線。
2. **岸の濡れ帯**(`RiverBankColor`): 帯メッシュに岸の帯を足す(`RiverRibbonSample::bankWidth / bankInset / bankHeights`。
   binder が水際の 0.4 m 内側(水面下)から外へ 1.5 m を 6 頂点 × 左右、地形の物理高さ + 15 cm で埋める)。頂点は uv.x = ±(2 + t)
   (PS は |uv.x| ≥ 1.5 を岸として扱う)、uv.y = 濡れ(水面からの高さ 0.35 m で 0 × 水際からの距離で 0。CPU)。
   PS は水パス前の不透明シーンのコピー(`WaterSceneColorAtPixel`)を濡れで最大 0.45 倍に暗くする(拡散は albedo に比例 =
   照明済みの色を同じ比で暗くするのは拡散についてほぼ厳密)。濡れの縁は世界 XZ のノイズで崩す。岸の頂点は FBM で変位しない。
   - 地形側(地表合成 + WorldData の DistanceWater)に入れなかった理由: 地表合成はノード単位のキャッシュで C++ 参照と ±1 LSB で
     突き合わせている・川を動かしたときの合成の作り直しの配線が要る・同時に地形の GPU 資源が別作業で変更中だった。
   - 制限: 濡れのつや(鏡面)は無い(暗くするだけ)。遠景の霧・大気もコピーごと暗くなる(わずか)。
   - 最初は 4 頂点・6 cm で、帯の頂点間(横 0.6 m・縦 1 m)で掘り込みの肩の折れ目に帯が潜り、深度テストで欠けて濡れの縁が
     のこぎり状になった(実機)→ 6 頂点・15 cm で解消。
- 検証: `RiverRibbon.BankStripsFollowTheTerrainWithWetnessAndFaceUp`(頂点数・uv の符号化・濡れ(水面下 1 / 外縁 0)・全三角形が +Y)。
  実機(2026-09-29・PL_TerrainBaseline の S 字): 水際に沿って暗い濡れ帯(縁はノイズで崩れる)、岸に打ち寄せる泡の線。

## 11. 変位パーティクル(2026-09-29 実装・実機確認済)= 講演の displacement particles(波紋・航跡)
- **形**: Effect の Renderer に **Kind = WaterDisplacement**(TOML `kind = "water"`)。粒を画面ではなく **水面変位バッファ**
  (カメラ中心の世界 XZ 48 m 四方・512²・R16G16F = 高さ m・泡の濃度。テクセル 9.4 cm。`WaterDisplacementWindow::Around` で原点をテクセル格子に
  揃える = カメラが動いても模様が泳がない)へ真上から平らな板として **加算** で描く(`Passes/WaterDisplacement.slang`)。
  - 半径 = 0.5 × Size.x × SizeScale、振幅 = Color.a × **WaterAmplitude**(m。負 = 窪み)。
  - 形 **WaterProfile**: `bump` = (1 − r²)²(航跡・押しのけた水)/ `ring` = r 0.75 に波頭・0.5 に谷(Size を時間で広げる = 広がる波紋)。
  - 泡 **WaterFoam**(TOML `foam`。産物の専用欄 `waterFoam` Field 14): 粒の泡 = Color.a × これ。bump は丘の形、ring は波頭にだけ乗る
    (白い輪)。川は泡の濃度 φ に足す(負 = 泡を押しのける = 焼いた泡の中に抜けを作る)。
  - 産物は既存の欄を流用(Facing = 形・UvTiles = 振幅・SizeScale = 半径倍率)。マテリアル・ソート・ライティングは使わない
    (cook が落とす = Hard 参照にもならない)。ランタイムの通常の粒描画(CollectDrawPackets)は kind 3 を飛ばす。
- **順序**: EffectNode(BeforeTransparents 15)がシミュレーション直後に描く(`EffectFeature::AddWaterDisplacementPass`。毎回 0 で消す)。
  水パス(10)はそれより前 = **次のフレームの水パスが読む**(窓も一緒に `RiverFeature::SetDisplacementWindow` で渡すので 1 フレーム
  遅れても位置はずれない)。川が無い / 無効 / 変位の Renderer が無いときは描かず、川は `displacementSrv` 無効 = 変位なし。
- **川の読み方**(`SampleRiverDisplacement`): 高さ + 1 テクセル差分の勾配。窓の縁 10% で 0 へ落とす。VS は頂点の高さに足し
  (`RiverFbmDisplacement`。1 回だけ読む)、PS は勾配を FBM の勾配に足して法線へ(頂点間隔より細かい波紋も法線で出る)、
  泡は φ へ。RiverParams は 128 B。
- デバッグ: `r.River.DebugView 6` = 変位バッファ(赤 = 上・青 = 下。±5 cm で飽和。緑 = 泡)。
- 検証: C# `EffectWaterDisplacementRendererTests`(産物の欄の流用・マテリアルが Hard 参照に出ない・TOML 往復)。
  実機(2026-09-29・PL_TerrainBaseline の S 字、`/Game/AnalyticTest/FX_RiverRipples`(rate 5/s・SphereLocation 3 m・ring・
  Size 3 m × SizeOverLife 0.2→1・alpha 1→0・amplitude 0.1・foam 0.8)): DebugView 6 で粒の位置に輪(波頭 + 内側の谷)、照明ありで
  波紋が法線に出る。泡なし(foam 0)だと焼いた泡の多い急流では泡の層に隠れて見えにくい → foam 0.8 で泡の上でも白い輪として見える。
- 制限: 泡は波頭の形に乗るだけ(泡テクスチャで千切れるが、粒ごとの寿命で広がる/流される泡ではない)。海(Ocean)は
  まだ読まない。窓は 1 つ(メインカメラ中心。分割ペインは最後に描いた view の窓)。粒の高さは水面の流れで流されない(粒の側で動かす)。

## 12. 岩などの障害物を焼きに入れる(2026-09-29 実装・実機確認済)= 講演の「障害物の後ろの渦」
- **入力**: RiverBinder が焼きの格子(RiverFlowDomain)の川底を、地形の物理高さに加えて **コライダー** で上げる(`ApplyFlowObstacles`)。
  World の物理(`WorldPhysicsAttachment::CastRay`。表示中のコライダーのボディ・面の意味論。Collision.md §3-8)へ、セルごとに水面 +10 m から下へレイを撃つ。
  - 障害物 = コライダーを持ち、地形でなく、動かない(剛体なし / 剛体が Static)entity。地形と動く物(キャラクターのカプセル・
    Dynamic / Kinematic)はヒットから除いて撃ち直す(歩くたびに焼き直さない)。StaticMesh 単独は当たらない(Collision.md D4)=
    岩は MeshCollider / プリミティブのコライダーを付ける。
  - 頂が川底より上 → 川底をそこへ(水面より上 = 乾いたセル = 壁 / 水面下 = 浅瀬)。**橋・張り出しは除く**: 川底から上へ撃って
    水面より上で下面に当たる = 下を水が通る(岩の中から上へ撃つと凸形状は開始点で当たり、メッシュは裏面を拾わない = 空きなし)。
  - 水面の上に浮いた物体(下面が水面より上)も同じ理由で障害物にならない(実機で最初に置いた球がこれ)。
- **焼き直し**: 枠組み `IComponentRenderBinder::CollectAffectedByEntityChanges`(同期点の変更 entity / 破棄 entity → 影響先)を足した。
  RiverBinder は「前回の焼きで障害物になった entity が変わった / 消えた」か「障害物になり得る entity が川の範囲 + 8 m で変わった」
  川を再同期する(変更は同じ同期点、破棄は次の同期点)。焼きの指紋に川底が入るので、同じなら焼かない。
- 依存: RenderIntegration → PhysicsIntegration(private。Integration 同士は可)。
- 実機(PL_TerrainBaseline の S 字・半径 1.5 m の球コライダーを水面の高さに): `River: ... obstacles=2 obstacleCells=10`・流体セル
  3382 → 3372。泡(DebugView 2)は岩の上流側に弧(流れがぶつかる所)、下流に暗い静かな後流。
- 制限: 焼き込み配置(Placement)の岩は query 層に無いので効かない。セル(約 0.5 m)より細い杭は拾えない。レイはセル中心 1 本。

## 13. 見た目の細部(2026-09-29 実装・実機確認済)= 濡れたつや・コースティクス・滝と段差・合流
1. **岸の濡れたつや**(`RiverBankColor` + 共有 `WaterWetFilmSpecular`): 暗くした不透明シーンに、薄い水膜の鏡面(空のプリフィルタ環境 ×
   Fresnel(F0 0.02)+ 太陽 GGX・CSM・雲影)を濡れで足す。法線 = 岸の帯の面(画素位置の微分)。粗さ = 水際 0.12 → 乾き際 0.45。
   (実機ではこの光源条件で差が小さく、つやは目視で強く確かめられていない)
2. **水底のコースティクス**(共有 `ShadeWater(..., causticsStrength)`。海は 0): 屈折で見える水底の点を太陽方向へ水面まで戻した XZ で、
   動くボロノイの縁 2 枚(0.4 m / 0.25 m・ゆがみ・幅の揺らぎ・ガウスの縁・交点が最も明るい)を引き、屈折色に掛ける(平均は変えない)。
   浅いほど強く(4 cm で立ち上がり、深さ × 0.5 で減衰)、影・雲影・太陽高度で弱め、画素の足跡が網目より粗い遠景は平均へ寄せる。
   最初の版(1 枚・一定幅・約 1 m)は割れたガラスの格子に見えた(実機)。`RiverSettings::causticsStrength`(既定 1)。
3. **滝・段差・跳水**(断面の表 `RiverFeature::BuildProfile`。RG32F 1 行・0.5 m 間隔・最大 4096): R = 水面の下り勾配(±1 m の差分)、
   G = 白波。PS は落水 = smoothstep(0.2, 0.6, 勾配)で流れを最大 3.5 倍速く(泡の模様が伸びる)・乱れと泡を上げる。段差の下は
   max(3 m, 3 × 半幅)で消える跳水の白波。**帯の頂点法線を流れの向きの勾配で傾けた**(上向きのままだと滝を下から見上げたとき
   裏面扱いで反転し、泡が真っ黒になった = 実機で踏んだ)。泡を平らへ寄せる先も共有シェーダで「上」→「面の幾何法線」に変えた。
4. **川どうしの合流**(`UpdateJunctions`・`FindRibbonPoint`): 端(終点 = 流れ込む / 始点 = 分かれ出る)が他の川の水面の中(半幅 × 1.02・
   高さの差 3 m 以内)なら、その川の中にある断面を受け側の水面 − 5 cm へ沈め(重なりの z ファイトなし)、端に白波(0.6)、受け側の
   合流点から下流 max(2 × 幅, 4 m)へ混ざりの白波(0.7)。帯の増減・変化の同期点で求め直し、変わった川だけ作り直す。
   - 罠: 描画の途中(UploadParams)で帯を作り直すと、そのフレームの描画が解放済みバッファを引く。同じフレームに 2 回作り直すと、
     作ったばかりの帯の転送が未実行のまま破棄される → `ReleaseMesh` で転送を取り消す(`CancelPendingBuffer`)。
- デバッグ: `r.River.DebugView 7` = 断面の表(赤 = 落水・緑 = 白波)。`r.River.ProfileDisable` 16 = コースティクス / 32 = 断面の表。
- 検証: `RiverProfile.*`(段差 → 落水と跳水・合流の白波・端の白波 / 合流の判定)、`RiverFeatureGpu`(支流の Acquire で本流と支流を
  同じフレームに作り直してグラフが回る・支流を外すと白波も外れる)。実機: S 字 + 斜面 (215, 245) → (216, 144) の支流 = 上部が落水
  (白い水の帯)、その下に跳水、本流との合流点に白波、コースティクスは水底の揺らめき。
- 制限: 落水は帯が斜面に沿うだけ(水が崖から離れて落ちる放物線・滝壺の水しぶきは無い = しぶきのエフェクトは未)。合流の流れは
  焼きに入らない(受け側の流れは変わらない)。川と海 / 湖は未。
