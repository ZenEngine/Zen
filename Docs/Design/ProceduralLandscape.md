# Procedural Landscape 仕様 — 非破壊地形編集 / バイオーム配置 / 焼き込み+実行時生成

作成: 2026-09-14(第 2 版。第 1 版の Horizon 起点を廃し、2018〜2026 の AAA 公開資料の共通項から仕様化。同日レビュー 2 回を反映: 差分再焼き・決定性・台帳の契約を §4.3/§4.4/§6 に固定)。状態: **設計(実装未着手)**。
土台 = `Terrain.md`(地形本体)・`TerrainSurfaceComposite.md`(地表合成)・`Foliage.md`(植生ジオメトリ/風/インポスタ/GPU 直書き散布)。
資料は概念参照のみ。コード・型名の引き写しはしない(既存ポリシー)。

---

## 0. 調査: 直近 AAA タイトルの共通項

| 出典 | 地形 | 配置 | 観察される共通項 |
|---|---|---|---|
| Snowdrop / Avatar: Frontiers of Pandora(GDC 2024 "Upgrading the Snowdrop Engine") | 32km²、1024m セルの相対座標 | **128m セクタ単位でオフライン焼き**(15 台で約 30 分・1 日数回)。out-of-date 時は実行時モードあり。配置 = 乱数位置 → 下向きレイキャスト → **明示コライダで交差判定** → 採用。親子階層をグラフで記述(成功した個体を seed に次を置く。「水の近く」等の付帯条件)。焼き形式 = セクタごとに型リスト+AABB、個体は SoA **17 B**(型 1 + 半精度スケール 2 + 固定小数座標 6 + 圧縮四元数 8)。7,000 万個体 = 約 1 GiB。**フィラー/マイクロディテール**は品質設定別のセクタ予算で stream 時に確率的に足す/切る。セクタ境界はチェッカーボード順(緑→白)で越境を許す | 焼き+実行時モード、セクタ、コライダ判定、階層、予算 |
| Dunia / Far Cry 5(GDC 2018 "Procedural World Generation") | World Machine + エディタ調整。地形テクスチャ・崖・淡水網も手続き | Houdini Engine で**夜間バッチ**(マシン非依存の決定性)。入力 = **abiotic マップ**(occlusion / flow / slope / curvature / illumination / altitude / wind)+ 手描き(sub-biome・淡水・道路・フェンス・崖マスク)。バイオーム = **recipe**(種ごとの viability 曲線。最も高い viability の種が勝つ。priority と priority radius)。サイズは viability に連動(林縁の先細り)。配置物が地形を**逆に**変える(根元テクスチャ・高さ・他種のマスク・tint) | abiotic 入力、recipe/viability 競合、非破壊で再生成 |
| Unreal Engine 5.6〜5.8 Landscape | **Edit Layers**(層ごとに height/weight、alpha・減算、ロック/非表示、既定 8 層)。**Splines 層**・**Patches 層**(手描き不可の手続き層。Alpha/Additive/Min/Max + priority + 円/角丸矩形フォールオフ)。Nanite テッセレーション変位。5.8 で Mesh Terrain(モディファイア積層の体積地形・実験) | — | 非破壊スタック、手続き層の分離、パッチの blend/priority |
| Unreal Engine PCG 5.5〜5.8 | — | 生成モード = Non-partitioned / **Partitioned**(格子・ストリーミング)/ **Hierarchical**(粗い格子の結果を細かい格子が参照)/ **Runtime**(生成半径・cleanup 半径・プーリング・フレーム予算)。**GPU 処理**(Custom HLSL・GPU スポナー = 個体は GPU 常駐のみ、衝突/物理/ナビ/RT なし)。Biome Core = ボリューム/スプライン/テクスチャで領域、優先度と局所ブレンド、生成器ごとに層重み、再帰的な子生成、除外ボリューム。5.8 で**生成結果への手動編集を上流と切らずに保持** | 3 モード併存、軽い物は GPU 実行時、手動上書き保持 |
| UE 5.7 Nanite Foliage / PVE | — | 植生ジオメトリ = アセンブリ(部品インスタンス)+ スキニング風 + 遠景ボクセル。配置は PCG に委ねる | ジオメトリと配置は別レイヤー(Zen も同じ) |
| Sucker Punch / Ghost of Tsushima・Yōtei(GDC 2021・2025 tech dive) | 地形テッセレーション+**変位バッファ**(雪・草刈りの「cut buffer」)。遠景は地形マテリアルをテクスチャに焼く | 配置規則は **GPU 上で解釈される関数型バイトコード**(テクスチャ規則と配置規則を同じ言語で)。草は compute で葉 1 本ずつ生成。Yōtei は 100 万超の遠景個体を GPU で 6 万に絞る(CPU 非介在) | 規則を GPU で評価、草は完全実行時、変位バッファ |
| Anvil / AC Shadows(GDC 2025) | 季節で材質・GI が変わる | 全植生が個別骨格+剛性マップ、**流体シミュ由来の風** | 風はフィールド(Zen M4 の局所力へ) |

**結論(仕様への反映)**
1. **二層構造**: 重い物(木・岩・小物・衝突体・ゲームプレイ関与)= **セクタ単位のオフライン焼き**(決定的・マシン非依存・差分再焼き)。軽い物(草・落葉・小石 = フィラー)= **GPU 実行時生成**(CPU 個体ゼロ)。Snowdrop / PCG / Sucker Punch / Skyrim 系がすべてこの分担。第 1 版で全部を実行時にする案は捨てる。
2. **配置は 3D 衝突を見る**(2D footprint だけでは密林で破綻。Snowdrop)。焼き側は明示コライダ、実行時側は距離場近似。
3. **abiotic マップ**を地形が所有し、配置・地表合成・ゲームプレイが共通に読む(FC5 / PCG Biome の height-density-flow フィルタ)。
4. **バイオーム = 領域 + recipe**。種ごとの viability 曲線と競合で決める(FC5)。優先度・局所ブレンド(PCG Biome)。親子(階層)生成(Snowdrop / PCG 再帰)。
5. **地形は非破壊スタック**(UE Edit Layers)。手描き層とスプライン/パッチ/侵食の手続き層を分離し、blend/priority で合成。
6. **手動上書きの保持**(UE 5.8 PCG)。焼き結果の個体を消す/動かす/固定する編集を「オーバーライド台帳」として持ち、再焼きで消えない。
7. **予算とスケーラビリティ**: セクタごとの個体予算・品質設定別のフィラー数(Snowdrop)。エディタでのバジェット検証。
8. **規則は単一定義から複数バックエンドへ落とす**(Sucker Punch のバイトコード相当)。Zen ではグラフ 1 つから **CPU 決定実装(整数/固定小数 = 焼きの正本)**と **Slang(GPU = 表示・実行時)**を生成する。GPU はベンダー間で結果が一致しないため、焼きの決定経路には使わない(§6.2)。

---

## 1. 現状(2026-09-14)と穴

| 領域 | ある | 無い |
|---|---|---|
| 地形 | ハイトマップ(R16)+ MaterialID(R8)+ 層 ≤16、quadtree cut + ジオモーフ、地表合成 A0〜A2、Jolt HeightField、FLIP 基準画像 | 編集レイヤー・ブラシ・スプライン/パッチ・侵食・描画側の穴・変位バッファ・ストリーミング・RT |
| 植生 | GPU 直書き散布(1 コンポーネント = 1 メッシュ、半径/密度/傾斜/密度テクスチャ/フェード/インポスタ/風)、ペイント植生 | 焼き込み配置・衝突判定つき配置・複数種の競合・親子生成・バイオーム・予算 |
| WorldData | 高さ/ID のみ。散布用の高さ場は binder が毎回 R32F へ焼く | abiotic 層(傾斜/曲率/流水/遮蔽/日照/距離場)・ペイント層・バイオーム ID・GPU 常駐 |
| ツール | マテリアル graph→Slang→cook、World Partition 真上地図、IPC 基盤 | 配置グラフ・地形ブラシ・層ペイント・バイオームエディタ・バジェット表示 |

---

## 2. 全体構成

```
[地形 編集レイヤースタック] ──cook: 合成──▶ 高さ / MaterialID(最終値)
        │ 手描き層・スプライン層・パッチ層・侵食層(手続き)
        ▼
[WorldData] ── abiotic 層(cook 派生)+ ペイント層 + バイオーム ID(セクタ格子・mip・GPU 常駐)
        ▼
[バイオーム定義 + 配置グラフ] ──cook──▶ PlacementRecipe{ レイヤー列: viability 式(CPU 決定実装 + Slang)/ footprint / 種集合 / 規則 }
        ▼
┌───────────────────────────┬─────────────────────────────┐
│ 焼き込み配置(オフライン・セクタ単位)     │ 実行時生成(GPU・タイル単位)           │
│ 木/岩/小物/衝突体/ゲームプレイ物         │ 草/落葉/小石/フィラー                  │
│ 台帳登録→候補→交差判定→階層→予算→副作用 │ Density→Generate→Place→GPU 直書き      │
│ 出力 = PlacedInstanceStream(16 B/個体)   │ 出力 = FoliageInstanceStream(既存契約)  │
│ + ID テーブル + オーバーライド台帳       │ (地表近似・初期版の対応範囲 §7)        │
└───────────────┬───────────┴──────────────┬──────────────┘
                ▼                          ▼
     stream 時に MeshletScene へ投入   FoliageFeature の GPU 範囲へ
     (衝突体は Jolt Body / Entity)     (CPU 個体なし)
```

---

## 3. 地形: 非破壊編集レイヤースタック

### 3.1 データモデル
- `TerrainAsset.EditLayers[]`(順序 = 適用順・下から上):
  `{ id, name, kind(Paint | Splines | Patches | Procedural), visible, locked, heightAlpha(−1..1: 負 = 減算), weightAlpha, heightUnit(int16 1 単位の m。既定 1 cm) }`。ピクセルは **アセット直下の並列 bulk リスト** `EditLayerHeightDeltas[i]`(int16 差分)/ `EditLayerMaterialIds[i]`(u8)/ `EditLayerMaterialWeights[i]`(u8。無し = 255)に置く(**実装済 2026-09-15**。`AssetBulkMap` はリスト要素内の bulk を集めないため。WorldData ペイント層は L1 後半で同じ形で追加)。
- **bulk の名前解決**: C# は宣言パスの ordinal 順で bulk を並べる(`EditLayer…` < `MaterialIdFile` < `SourceFile`)。native cooker は `AssetFileHeader::bulkNames`(BulkNames セクション。2026-09-15 に C++ 読みを追加)で名前解決する。位置 [0]=高さ/[1]=ID の従来仮定は BulkNames 無しの旧ファイルだけのフォールバック(ID マップ取り込み時に高さと ID が入れ替わる旧バグを修正)。
- **Paint 層** = ブラシで書く唯一の層。**Splines / Patches / Procedural 層は手描き不可**(UE と同じ分離。手続きの再生成で手描きが消えない)。
- **Patch**(`TerrainPatch` = 矩形/円の高さ・重み・WorldData パッチ。ソース = テクスチャ資産 / 内部テクスチャ / メッシュ投影): `blend(Alpha | Additive | Min | Max)`・`priority`(Additive は順序無関係)・フォールオフ(円 / 角丸矩形)。用途 = 建物基礎・道路・クレーター・配置物の根元(§6.3 手順 6)。
- **Spline**(道路/川/尾根): 幅・法肩・落ち込み・層 ID・WorldData(Road/Water 距離場の元)。Patches と同じ blend で高さに乗る。
- **Procedural 層** = 侵食(熱 + 水力。粒子法。エディタ「Bake」= オフライン compute)や外部ツール(Houdini/Gaea)からの再取り込み。入力 = 下位層の合成結果、出力 = 高さ差分 + Wear/Flow/Deposition のペイント層。
- 上限: 既定 8 層(CVar/プロジェクト設定)。

### 3.2 合成(cook 純関数 `ComposeTerrainEditLayers` = `TerrainCook/EditLayerCompose.h`。**実装済 2026-09-15**)
- 高さ: h = base + Σ_visible heightAlpha × heightUnit × delta(層順に逐次加算・FMA なし。穴は穴のまま)。ID: base(無ければ 0)から層順に、weight/255 × weightAlpha ≥ 0.5 のテクセルで層の ID に置換(重み R8 は将来の多層ブレンド用にそのまま渡せる)。Alpha/Additive/Min/Max の blend 種別は Patches 層(L6)で足す。
- cooker は payload の `EditLayers` と名前解決した bulk を読み、ノード構築の前に全体場へ合成する(cooked product は不変 = ランタイムは編集レイヤーを知らない)。矩形合成 `ComposeTerrainEditLayersRect` は全体とバイト一致(ブラシの差分更新用)。
- 同じ関数を **エディタ実機の GPU プレビュー CS** で走らせ、ブラシ中は dirty セクタだけ再合成(整数出力で cook 結果とバイト一致テスト)。
- テスト: 各 blend の解析ケース(平面に円パッチ Additive/Min/Max)、順序依存、alpha 負の減算。

### 3.3 ブラシ(IPC)
- `TerrainBrushStrokeMsg{ layerId, target(Height | MaterialId | WorldData:name), points[](worldXZ, pressure), radius, falloff, strength, mode(Raise/Lower/Smooth/Flatten/Noise/Set/Add/Sub) }`。1 フレーム 1 メッセージに点列をまとめる。
- ランタイム: ハイトフィールド交点 → 該当セクタの層テクスチャへ CS 書き込み → `ComposeEditLayers` CS → 派生層(§4.3)再計算 → 頂点/地表合成/物理(HeightField 部分更新)dirty。
- 保存: readback → C# bulk → 再 cook。Undo = ストローク前のセクタ矩形スナップショット(エディタ Document)。

### 3.4 描画側の穴・変位バッファ(口だけ切る)
- 穴: MaterialID 255 = 穴。`TerrainVertexGen` が三角形を退化。物理は既存 FLT_MAX。
- **表面変位バッファ**(雪・草刈り・轍の共通口): カメラ追従 RT(R16 高さ差分 + R8 フラグ)を `TerrainVertexGen` と草の Place 段が読む。書き手(足跡・刃)は本書の外。Yōtei の cut/displacement buffer と同じ分離。

---

## 4. WorldData(地形所有の 2D 層群)

### 4.1 層一覧

| 層 | 由来 | 形式 | 解像度 | 依存範囲(§4.3) | 用途 |
|---|---|---|---|---|---|
| Height | 編集レイヤー合成(既存) | R16 | 0.5 m | 局所(ハロ 0) | 高度・接地 |
| Slope | cook 派生(中央差分・度) | R8 | 0.5 m | 局所(ハロ 1) | 傾斜条件 |
| Curvature | cook 派生(ラプラシアン、符号付き) | R8 | 0.5 m | 局所(ハロ 1) | 稜線/谷 |
| Flow | cook 派生(D8 累積 → log) | R8 | 4 m | **大域**(全体再計算) | 水路・湿地 |
| Occlusion / Illumination | cook 派生(方向スキャン AO / 太陽方位 1 方向。走査距離 `scanRange` = 層定数) | R8 | 2 m | 有限(ハロ = scanRange) | 苔・陰地植生 |
| Wind | cook 派生(地形勾配からの風向近似)or ペイント | RG8 | 2 m | 局所(ハロ 1)/ペイント | 風下の植生傾き・種選択 |
| Distance: Water / Road | 派生(スプライン層・海面高度から **R 打ち切り厳密 EDT**) | R8(m の対数) | 1 m | 有限(ハロ = R) | 岸辺・道端 |
| Distance: Object(占有マスク) | 焼き込み配置の**最終集合**から生成(§6.3 手順 6)。**Runtime tier 専用の入力** | R8 距離 + R8 占有 | 1 m | 有限(ハロ = R) | 草の排他(地表近似) |
| Paint[N] | ブラシ(Paint 層に所属)。既定 4(Density / Wear / Variation / Custom) | R8 | 1 m | 局所(ハロ 0) | 意図の直接指定 |
| Biome | ブラシ(Set)+ バイオームボリューム/スプラインの焼き | R8 ID + R8 重み | 1 m | 局所(ハロ = blendRange) | 種集合・色・風プロファイル |
| MaterialID(+重み) | 編集レイヤー合成(既存) | R8 | 0.5 m | 局所(ハロ 0) | 層に応じた植生 |

- 座標系: セクタ格子(128 m)を共有し、層ごとに解像度を持つ(表)。各層は 2:1 の mip 列を持つ(高さと同じ間引き規則)。**配置式が読む mip は層ごとの cook 定数「論理 mip」**(§4.4)。
- 格納: `TerrainNodeRecord` に層ごとの chunk(`slopeChunk`…`biomeWeightChunk` = Field 9/10/11..22。mip = LOD 段 = ノード)。全層 257² u8 で 0.5 m 格子に揃える(粗い層は cook が最近傍で持ち上げる。**実装済 2026-09-15**)。派生層は cook 純関数(`TerrainCook/WorldDataBuild.h`・`FlowBuild.h`・`OcclusionBuild.h`・`DistanceField.h`)。ペイント層は `TerrainAsset.WorldDataPaint[i]` bulk。
- 値はすべて**量子化された整数**(u8/u16)として product に置く。配置(焼き・実行時)と地表合成はこの整数を読む = 両者が同じ値を見る(浮動小数の中間値を配置の入力にしない)。
- GPU: `TerrainRenderResource` が層ごとの Texture2DArray(ノード = スライス)。常駐は §4.4。植生 binder の R32F 焼きは廃止。
- 更新: 編集で dirty のセクタだけ派生層を再計算(§4.3 の範囲規則)。cook と GPU プレビューは同式・整数出力でバイト一致テスト。

### 4.2 公開 API
- C++: `ITerrainWorldData::Sample(layer, worldXZ, mip)`(cook 結果の整数値。ゲームプレイ/AI 用)。GPU: `WorldDataSampler`(Slang モジュール。地表合成・草が読む)。焼き経路は §6.2 の CPU 決定実装が同じ整数値を読む。

### 4.3 差分更新の契約(層ごとの依存範囲)
「dirty セクタだけ更新」は層ごとに依存範囲を宣言し、**ゲート = 差分更新の結果が全体更新の結果とバイト一致**で固定する。

| 分類 | 規則 | 該当層 |
|---|---|---|
| 局所 | 出力テクセルは入力の半径 h(ハロ)以内だけに依存。再計算領域 = dirty 矩形 + h | Height/Slope/Curvature/Paint/Biome/MaterialID/Wind |
| 有限範囲 | 層が定数 R(走査距離・打ち切り距離)を持ち、出力は入力の半径 R 以内だけに依存。再計算領域 = **変更前後の入力範囲を R 拡張した領域**。その領域の計算には外側 R 以内の入力(物体・高さ)も入力として与える | Occlusion/Illumination/Distance(Water/Road/Object) |
| 大域 | 依存範囲が有限でない。局所更新を**しない**。粗い解像度(4 m)でマップ全体を非同期に再計算し、結果が閾値以上変わったセクタだけを下流(配置)の dirty にする | Flow |

- **距離場は R で打ち切った厳密 EDT**(1 次元分離の厳密距離変換、または物体が疎なら総当たり)。JFA は近似で、参照した種子集合により誤差が変わるため局所/全体の一致が保証できず**不採用**。「変更矩形で閉じる」根拠は打ち切り半径 R であって計算法ではない。
- 各層の h / R は cook 定数(層定義)。変更 = product 世代更新 = 全体再計算。
- テスト: 各層で「ランダム編集 → 差分更新」と「全体再計算」を比較しバイト一致(`WorldDataIncrementalTest`)。局所 EDT と全体 EDT も同テストで固定。

### 4.4 常駐と論理 mip
- **論理 mip**: 配置レイヤー(焼き・実行時とも)が読む各層の mip は cook 定数(footprint から決める)。常駐状況で変えない。
- 実行時(Runtime tier)は、タイルの生成に必要な層 × 論理 mip が常駐していない場合、**そのタイルの生成を保留し既存結果を維持**する(粗 mip での代替生成はしない = カメラ往復で個体が入れ替わらないため)。常駐マネージャは生成半径内の論理 mip を最優先で常駐させる。
- **表示用**(地表合成・デバッグ表示)は粗 mip 代替を許す。配置用と表示用は常駐要求の種別を分ける。
- 予算: 層ごとの解像度(表)で 32 km² の全層全段 ≈ 0.6 GiB(0.5 m 層 3 枚 × 128 M texel × 1.33 + 2 m/1 m/4 m 層)。GPU 常駐はカメラ周辺の必要セクタのみ、上限 = CVar `r.Terrain.WorldData.BudgetMB`(既定 256)。超過時は生成半径を縮める(粗 mip へ退避しない)。最大面積の目安 = 64 km²(セクタ 4096 個・product 索引は 16 bit)。

---

## 5. バイオームと配置レイヤー(recipe)

### 5.1 バイオーム定義 `BiomeAsset`('BIOM')
- `{ name, priority, blendRange(m), blendNoise, layers[]: PlacementLayer, colorRamp(tint), windProfile(Trees/Plants/Grasses/Special), surfaceOverrides(層 ID の置換: 落葉層など) }`。
- 領域指定は 3 通り: **ボリューム**(Entity の箱/凸)・**スプライン**(閉曲線)・**ペイント**(WorldData Biome 層)。cook で Biome 層(ID + 重み)に焼く。重なりは priority、境界は blendRange + ノイズで局所ブレンド(重みは viability に乗る)。

### 5.2 配置レイヤー `PlacementLayer`
```
PlacementLayer{
  layerGuid(永続), name, tier(Baked | Runtime), essential(bool: 衝突/ゲームプレイ関与 = 品質で省略不可),
  species[]: { meshGuid(or Prefab), weight, sizeByViability(ramp), collider(Sphere | Capsule | Box: 焼き時の交差判定形状) },
  viability: 式(グラフ or 組み込みプリセット)            // 0..1。WorldData と親個体の情報が入力
  footprintMeters(→ 格子 = 128 m / 2^k に量子化。latticeVersion), density(個体/100m²), exclusionGroup, priorityRadius,
  placeRules{ alignToNormal(0..1), yaw(Random | Slope | Wind), scale(min,max), sink, collision(None | Static | Entity), attempts, maxProtrusion(m) },
  children[]: PlacementLayer(親個体を seed に相対配置。childOffsetMax(m)。attach 条件 = viability 式に「親からの距離」入力)
  terrainEffects{ rootPatch(高さ/層 ID/WorldData への Additive パッチ), speciesMask(他種の viability を下げる) }
  budget{ maxPerSector, qualityTier(Low/Med/High で残す割合。essential=true では無視) }
}
```
- **viability 競合**: 同じ exclusionGroup 内では、候補点で最も高い viability(× バイオーム重み × priority)の種が勝つ。priorityRadius 内は priority の高い種が先に判定。サイズは viability に連動。
- **tier** で焼き/実行時を分ける。Runtime tier は衝突・子生成・terrainEffects を持てない(初期版の対応範囲。§7)。
- **格子(lattice)**: 候補セルの格子は footprint を 128 m / 2^k に量子化して決め、`density` は採用しきい値にだけ効く(格子を変えない)。footprint 変更 = `latticeVersion` 更新 = そのレイヤーの候補 ID が全て無効(§6.5 の移行規則)。

### 5.3 配置グラフ(viability 式の記述)
- `PlacementGraphAsset`('PLCG')= viability 式をノードで書く道具。ノード語彙: `WorldData(layer)` / `Range` / `Curve(ramp)` / `Noise` / `Distance(layer)` / `ParentDistance` / `Multiply/Add/Max/Min/Lerp/Remap/Invert` / `BiomeWeight` / `Output(viability)`。
- cook = 式を平坦化 → **2 バックエンド**: (a) **CPU 決定実装**(C++、整数/固定小数 Q16.16。焼きの正本)、(b) Slang(GPU。エディタのヒートマップ表示と Runtime tier)。定義はグラフ 1 つ。
- 決定実装の演算規則: Noise = 整数ハッシュ値ノイズ + 固定小数補間(超越関数なし)。Curve = 固定小数の区分線形。WorldData 読み = 整数テクセルの固定小数双一次(論理 mip 固定)。出力 viability = u16。**浮動小数型を決定経路のモジュールで使わない**(静的検査 lint で強制)。
- GPU 側は同じ整数入力から同じ式を評価するが一致は要求しない(表示・実行時専用)。テストは「CPU 決定実装 == C# 参照(整数)」を厳密一致、「GPU == CPU」は許容差つき。
- 組み込みプリセット(グラフ無し): 傾斜×高度×密度ペイント(現行 `FoliageScatterComponent` 相当)。

---

## 6. 焼き込み配置(Baked tier)

### 6.1 単位と越境(依存を構造で 1 ホップに制限)
- **セクタ = 128 m = 原子単位**。セクタ内の競合連鎖(A を消す → B 採用 → C 棄却 …)は**セクタ全体の再解決**で吸収する(セクタ内は常に全再計算。部分更新はしない)。
- 越境依存は**チェッカーボード 2 相**で構造的に 1 ホップに限る:
  - 相 A セクタ: 隣を参照せず解決。個体は `maxProtrusion` まで隣へはみ出せる(はみ出し分は隣セクタのチャンクにも AABB 登録)。
  - 相 B セクタ: 8 近傍の相 A **最終集合**(はみ出し個体を含む)を固定コライダとして入力し解決。はみ出し不可。
  - よって再焼き集合 = dirty セクタ ∪ (dirty が相 A なら、その 8 近傍の相 B)。相 B の変更は自分だけ。競合の波及は定義上ここで止まる。
- dirty 判定の入力: セクタが読む WorldData(層 × 論理 mip、§4.3 で更新された領域)・バイオーム・レイヤー定義・台帳(§6.5)・8 近傍の相 A 最終集合(相 B のみ)のハッシュ。
- 差分再焼きの**ゲート = 全体再焼きとバイト一致**(`PlacementIncrementalTest`: ランダム編集列で比較)。
- CLI: `zen bake-placement <level> [--sectors ...] [--full]`。夜間/CI は `--full` で差分との一致も検証。

### 6.2 決定性の境界(焼き全体)
「同じ入力なら、どの対応環境でも同じ出力」を焼きの契約とする。対象は viability だけではなく焼きの全経路:

| 段 | 規則 |
|---|---|
| 入力 | WorldData 整数テクセル・バイオーム層・レイヤー定義・台帳・seed。浮動小数の入力は cook 時に量子化済み |
| 乱数 | `hash(layerGuid, sector, cellIndex, attempt, parentId)` の整数ハッシュのみ。スレッド id・時刻・順序を混ぜない |
| 候補座標 | セクタ相対の固定小数(出力形式と同じ u16 格子) |
| viability | §5.3 の CPU 決定実装(Q16.16 → u16) |
| 順位 | (priority, viability u16 降順, candidateId ハッシュ) の全順序。同点は ID で決める |
| 接地・交差判定 | **Jolt を使わない**。焼き専用の整数幾何(`PlacementGeometry.h`): ハイトフィールドの固定小数双一次、球/カプセル/箱の交差を固定小数で。Jolt はランタイムの物理であり、焼きの決定性境界の外に置く |
| 子生成 | 親の確定位置(固定小数)からの相対オフセット = 乱数 × childOffsetMax(固定小数) |
| 出力パック | 四元数 smallest-three(整数)・f16 スケール(丸め方向固定) |
| 逐次性 | セクタ内の解決は単一スレッド逐次。並列はセクタ間のみ(セクタは互いに独立、相 B は相 A 完了後) |

- 保証環境: x64(Windows/Linux)・ツールは同一構成(Profile)。Debug/Profile・異なる CPU 世代・OS 間でバイト一致を CI で検証(`PlacementDeterminismTest`)。
- 静的検査: 決定経路のモジュールで `float/double` を禁止(lint)。整数演算のみなのでコンパイラ最適化や FMA の影響を受けない。

### 6.3 アルゴリズム(セクタ・レイヤー順)
1. **台帳読込**(§6.5): Pin/Move 個体を実体情報から復元し**固定個体**として登録(コライダ挿入・予算計上)。Delete と Move 元の候補 ID を**除外集合**に入れる(子孫 ID も除外)。
2. **Density**: viability を格子セルで評価(CPU 決定実装)→ 候補点(青ノイズ点パターン × しきい値)。除外集合の ID は候補にしない。
3. **Resolve / Place**: 順位(§6.2)で走査。接地 → 交差判定(固定個体・相 A 近傍・既採用) → 不成立なら `attempts` 回だけ再試行。
4. **Children**: 採用個体を seed に子レイヤーを同手順で(深さ上限・比率)。固定個体を親とする子も生成する(Move した親の子は新位置から再生成。ID は親 ID 経由で安定)。
5. **Budget**(親子整合つき): `maxPerSector` 超過は非固定の**根個体**を viability 昇順に落とし、落とした個体の**子孫は一緒に落とす**(部分木単位で計上)。固定個体は落とさないが予算に**計上**する。固定個体だけで予算を超える状態はエディタ側の検証で **Pin を拒否**して作らせない(実行時免除ではない)。品質 tier フラグは `essential=false` のレイヤーにだけ付く。
6. **副作用**(最終集合から): rootPatch を Patches 層へ、Object 距離場/占有マスク(§4.1、R 打ち切り厳密 EDT)を更新。削除・予算落ちした個体の副作用は残らない。配置は「パッチ適用前」の WorldData を読む契約で循環を切る(2 周目は回さない)。

### 6.4 出力 `PlacedInstanceStream`(product。セクタ = 1 チャンク)
- セクタヘッダ: 型テーブル(meshGuid/prefab → index)、AABB、レイヤー別 count、はみ出し個体の参照(相 A のみ)。
- 個体 **16 B**(描画用): 型 index u8 / フラグ u8(品質 tier 2bit・essential・固定) / 位置 = セクタ相対固定小数 3×u16 / 一様スケール f16 / 回転 = smallest-three 32 bit / seed u16。
- **ID テーブル**(別チャンク、編集・台帳用。ランタイムは読まない): 個体 index → `CandidateId` 8 B ハッシュ + 親 index。

### 6.5 オーバーライド台帳 `PlacementOverrides`(レベル所有)
- **候補 ID(永続)** = `hash(layerGuid, latticeVersion, originSector, cellIndex, attempt, parentCandidateId)`。
  - `cellIndex` は §5.2 の量子化格子上の index。`density` の変更や予算では振り直されない(格子は footprint だけで決まる)。
  - `originSector` = 候補を生成したセクタ。**Move で所属セクタが変わっても ID は不変**(台帳は現在セクタを別欄に持つ)。
  - `latticeVersion` 変更(footprint 変更)= そのレイヤーの ID 全無効。エディタは影響する台帳項目を列挙し、Pin/Move は「実体情報で再登録(ID なし固定個体)」か破棄かを選ばせる(`zen migrate-placement-overrides`)。
- 項目: `{ candidateId, op(Delete | Move | Pin), currentSector, instance(型・レイヤー・TRS・seed: Move/Pin は実体を丸ごと保持 = 元候補が消えても復元可) }`。Delete は子孫 ID を暗黙に含む。
- 適用順は §6.3(事前登録 → 生成 → 予算 → 副作用)。「Place の後に台帳を当てる」形は取らない。
- **保存形**: レベル `EntityAsset.Extensions` の Kind `"placementoverrides"`(JSON。`candidateId` は 10 進文字列、位置は地形原点基準 m の float。`PlacementOverridesLevelExtension`)。焼きホストへは 'PLOV' v1(48 B レコード・Q16.16)へ落として渡す。
- **CLI(実装済 2026-09-15・`zen placement.override`)**: 個体は焼き結果 product(`<LevelName>_Placement.znasset`。`--product` で指定)を `PlacementProductReader`(ZPRB root + セクタ + exact/id チャンク)で読み、候補 ID か最近傍で引く。
  - `zen placement.override <level> --op delete --id <candidateId>` / `--near x,y,z`(ワールド m の最近傍)
  - `zen placement.override <level> --op move|pin (--id|--near …) [--to x,y,z] [--scale S] [--yaw deg | --rotation u32]`(未指定は焼かれた実体の値を保持。`--to` はワールド m → 台帳には原点基準 m と `currentSector` を入れる)
  - `zen placement.override <level> --list` / `--clear <candidateId>|all`
  - 同じ候補 ID は 1 項目(更新)。空になった台帳は拡張ごと消す(Capture と同じ規則)。レベルは同じ AssetId/エディタメタデータで書き戻す。反映は次の `bake-placement`(§6.3 手順 1 の事前登録)。
- 衝突体: `collision=Static` は stream 時に Jolt へまとめて登録(`PhysicsShapeCache` 共有)。`Entity` は Prefab として実体化(予算で絞る)。essential なレイヤーは品質設定で描画も衝突も落とさない。

### 6.6 stream/描画
- World Partition セルの常駐に連動してセクタチャンクを読み、`MeshletScene` へ範囲一括投入(CPU 行列配列は作らない = `MeshFeature` の範囲 API を焼き個体用に足す)。
- 品質設定(Low/Med/High)= `essential=false` の個体だけ tier フラグで投入前に間引く。essential は常に投入(描画と衝突を分けない = 透明な障害物を作らない)。
- 遠景: 木は既存インポスタ、岩は距離カリング。セクタ AABB(はみ出し込み)で HZB カリング。

---

## 7. 実行時生成(Runtime tier = 草・落葉・小石・フィラー)

- **初期版の対応範囲**: 地表(地形ハイトフィールド)上のみ。衝突・子生成・terrainEffects・RT 反射なし。焼き個体との排他は **地表の占有マスク + 距離場による近似**(橋・張り出しの上下は区別しない。高さ区間つき占有は拡張口だけ切る)。
- タイル = 32 m ワールド固定格子、カメラ周辺リング、レイヤーごとに生成半径。**タイルキャッシュ**(保持・破棄・更新キュー)を新設: 既存散布は全セルを毎フレーム再生成する契約なので、L3 で「タイル単位の生成・保持・入力変更時の再生成」に置き換える(見積もりに含める)。
- **Density → Generate → Place**: viability(GPU バックエンド)をセル中心で評価 → 決定的しきい値 + 青ノイズオフセット → 接地(WorldData Height の論理 mip + 変位バッファ §3.4)→ `FoliageInstanceStream` → `MeshletScene::AcquireGpuInstanceRange` へ直書き。
- 必要な層 × 論理 mip が未常駐なら生成を保留し既存タイルを維持(§4.4)。
- 排他: 同 footprint はレイヤードしきい値(1 セル 1 個体)。焼き個体とは占有マスク/距離場(§4.1)を viability に掛ける。
- 草は将来ブレード生成モードを同じ Place 段の出力先として足せる口を残す(`FoliageInstanceStream` に「プリミティブ種別」1 byte)。
- 既存 `FoliageScatterComponent` = 「Runtime tier・プリセット式・バイオーム無し」の 1 レイヤーとして同経路に乗せる(互換維持)。

---

## 8. エディタ

| 機能 | 内容 |
|---|---|
| 地形モード | ツールバー: Sculpt / Paint(層 ID)/ WorldData Paint / Biome Paint / Splines / Patches。編集レイヤーパネル(順序・可視・ロック・alpha)。 |
| バイオームエディタ | BiomeAsset のレイヤー表(種・viability プリセット or グラフ・footprint・予算・essential)。viability ヒートマップ(GPU バックエンド)を真上地図へ重ねる。 |
| 配置グラフエディタ | Nodify(マテリアルと共有基盤)。プレビュー = 選択セクタの viability 画像。 |
| 焼き | 「Bake Placement」(dirty セクタ + 依存)/ CLI。進捗はセクタ地図に着色。焼き個体の選択・削除・移動・固定 → 台帳。Pin が予算を超える場合は拒否して理由を表示。 |
| バジェット | セクタごとの個体数/型数/三角形数/固定個体数を真上地図に着色。上限超過は保存時警告。 |
| 侵食 | Procedural 層の「Bake Erosion」。結果は層としてオン/オフ可。 |

---

## 9. 実装順とゲート

依存: L0 → L1 → L2 → **L2.5(最小一貫動作)** → L3 → L4 → L5 → L6 → L7。各段は単独でエディタ実機確認できる粒度。

| 段 | 内容 | ゲート | 主な実体 |
|---|---|---|---|
| **L0 WorldData 最小**(Height/Slope/Curvature + 共通サンプラ) | 3 層を cook 純関数で生成、整数 product 格納、GPU 常駐、`WorldDataSampler`(GPU)+ CPU 整数読み。差分更新(§4.3 局所規則)。植生 binder の R32F 焼き置換。Flow/Occlusion は**入れない** | 平面・放物面・鞍の解析値一致。セクタ境界一致。**差分更新 == 全体更新(バイト一致)**。`FoliageGpuScatterTest` 不変 | **実装済 2026-09-15**: `TerrainCook/WorldDataBuild.h/.cpp`(全体計算/差分更新/ノード化)・`TerrainNodeRecord.slopeChunk/curvatureChunk`(Field 9/10 = wire 更新・全地形は再 cook)・`ResTerrain::ReadNodeWorldData`・`Engine/Terrain/TerrainWorldData.h`(CPU)・`ZnShaders/Terrain/WorldData.slang`(GPU。`TerrainWorldDataParams` 48B + 行テーブル 16B。ノード index は採番規約から算術)・`TerrainRenderResource::WorldData()`・`FoliageScatterGen.slang` の接地を WorldData 直読みに置換(binder の R32F 焼き/`FoliageScatterDesc.heights` 廃止)。テスト: `TerrainCookTests` `TerrainWorldData.*`(解析値/穴/セクタ境界/差分==全体/解析ハイトマップ)・`RendererTests` `TerrainWorldDataGpuTest.*`(GPU サンプラ == CPU 参照・3×2 セクタ・全 LOD/スロット・範囲外・層欠損)。常駐は per-node テクスチャ(既存パターン)で、Texture2DArray 化は疎化(段階 B)と一緒に。 |
| **L1 編集レイヤー + ブラシ** | EditLayers(Paint 層)・`ComposeEditLayers`(cook + GPU)・ブラシ IPC・Undo・保存 | 基準画像不変(層なし)。ストローク後に描画/物理/WorldData が同じ高さ。GPU 合成 == cook バイト一致 | **L1-a 実装済 2026-09-15**: `TerrainAsset.EditLayers` + 並列 bulk(`AddPaintLayer`/`RemoveEditLayer`)・`EditLayerCompose.h/.cpp`(TerrainCookTests `TerrainEditLayer.*` 4 本)・cooker の名前解決+合成(C# `Cook_WithEditLayerAndMaterialIds_*`)・`AssetFileHeader::bulkNames`。**L1-b 実装済 2026-09-15**: `ZnRenderer/TerrainEditSession.h`(LOD0 セクタごと base R32F / delta R16_SINT / composed R32F。`Begin(terrain, lod0Heights, alpha, unit)` → `UploadDelta`/`MarkSectorDirty` → `AddPasses` = 合成 `Passes/TerrainEditCompose.slang` → WorldData 再計算 `Passes/TerrainWorldDataGen.slang`(dirty ∪ 4 隣接 = ハロ 1)→ 祖先を段ごとに `Passes/TerrainEditDownsample.slang`(cook の欠け象限フォールバックと同規則)→ `TerrainFeature::MarkNodeDirty`。`ReadbackComposed`/`ReadbackDelta` で保存・物理更新用に読み戻し)。ノードテクスチャは UAV|CopySource(`TextureRenderResource::Create` の extraUsage)。**バイト一致の仕掛け**: 傾斜の量子化を atan ではなく勾配²のしきい値表(`TerrainSlopeGradientSqThresholds`、cook と GPU が同じ表・同じ float 比較)に、高さ/曲率の丸めを「+0.5 して切り捨て」(HLSL round は偶数丸め)に統一、`precise` で FMA 縮約禁止。RendererTests `TerrainEditGpuTest`(3×2 セクタ・LOD3・ランダム差分・全ノードの高さ/Slope/Curvature がバイト一致・読み戻し一致・dirty 伝播)。**L1-c 実装済 2026-09-15(実機目視未)**: ブラシ CS `Passes/TerrainBrushApply.slang`(CPU 正本 `TerrainCook/BrushApply.h`。重みは距離²で定義 = sqrt 不使用。Raise/Lower/Flatten、32 スタンプ/dispatch)+ `TerrainEditSession::ApplyStroke`(影響セクタ = スタンプ円 AABB)。ランタイム `TerrainBrushSubsystem`(EditorRuntime。`IViewportClient::SetToolCapture/GetToolPointer` で素の LMB ドラッグを捕捉 → カーソルレイ → 物理高さのレイマーチ交点 → 半径/4 間隔のスタンプ → セッション。release で触ったセクタの delta を `TerrainEditSectorDeltaMsg` でエディタへ、composed を `ResTerrain::MutablePhysicsHeights` + `WorldPhysicsAttachment::RebuildTerrainSector` で物理へ)。IPC = `TerrainBrushToolMsg`(宣言的全量)/ `TerrainEditUploadDeltaMsg`(Undo/Redo・initial=1 は既存差分 = base を戻して二重適用防止)/ `TerrainEditSessionBeganMsg`。エディタ = ビューポートツールバーのブラシトグル + Raise/Lower/Flatten + R/S/H/T(`ViewportService.TerrainBrush` が真実、再接続で再送)、`TerrainEditContribution` がセクタ差分を `TerrainAsset.EditLayerHeightDeltas[layer]` の矩形へ書き戻し `IUndoRedo` へ前後スナップショット(Undo/Redo はランタイムへセクタ丸ごと再送)。テスト: RendererTests `TerrainEditGpuTest.BrushStrokeMatchesCpuReference…`(GPU delta == CPU 参照。丸め境界の 1 LSB だけ許容 = ブラシは GPU が正本で、保存される delta から cook が合成し直す)。**実機目視済 2026-09-15**(`PL_TerrainBaseline` / `T_Saddle`。エディタ自動化 = `zen editor start --allow-eval` + eval + マウス注入): ストロークで地形が盛り上がり、`terrain.probe`(新設コンソール: 物理レイキャスト高さと CPU 高さ場を同点で出力。引数省略 = 直前スタンプ位置)で物理 == CPU 高さ、Undo/Redo で描画・物理とも往復、Save All → 再 cook(`Intermediate/Cooked/<guid>.znasset`)→ 再起動後も盛り上がりが残り、ブラシ再有効化(initial delta)で二重適用なし。**直した罠**: (1) Undo の「前」スナップショットをセクタごとに取ると共有境界列が隣の「後」で汚れ縦線が残る → ストロークの全セクタが揃ってから前後を取り 1 段にまとめる(`TerrainEditContribution.RestoreGroup`)。(2) `TerrainEditSession::UploadDelta` が touched に入れず Undo/Redo 後の物理が古いまま → touched に入れる(initial は入れない)。(3) upload と同じフレームで読み戻すと古い delta を掴みエディタへ返して新しい Undo 段を積み Redo が消える → `_pendingReadbackFrames` で 1 フレーム遅らせる。**残(L1 仕上げ)**: 編集レイヤーパネル(層の追加/可視/alpha の UI。今は層 0 を自動生成)、マテリアル ID/WorldData ペイント、ブラシのカーソル表示。 |
| **L2 レイヤー定義 + 決定実装** | `PlacementLayer`(プリセット式のみ。グラフ UI は後)・CPU 決定実装(整数 lint 込み)・`PlacementGeometry.h` | CPU 決定実装 == C# 参照(整数厳密)。Debug/Profile・2 機種でバイト一致 | **実装済 2026-09-15**: `Engine/Sources/PlacementCook`(lib。決定経路 = 整数/Q16.16 固定小数のみ。`PlacementLintTest` がソースに float/double が無いことを固定)= `FixedPoint.h`(Mul/Div/Sqrt/Sin/Cos/Atan2/ToHalf = 整数多項式・整数 sqrt)・`PlacementHash.h`(splitmix64 系 `MakePlacementCandidateId(layerGuid, latticeVersion, originSector, cellIndex, attempt, parentId)`・値ノイズ)・`PlacementTypes.h`(`PlacementWorldDataLayer` 16 層 = 地形 `TerrainWorldDataSlot` と同値・`PlacementLayerDesc`/種/規則/予算/台帳/結果)・`PlacementGeometry.h`(固定小数双一次・法線・XZ 円 + Y 区間の交差・smallest-three 四元数)・`PlacementViability.h`(命令列 17 op のレジスタ機械 + プリセット `BuildPresetPlacementViability`)。GPU バックエンド = `ZnShaders/Placement/Viability.slang`(同じ int32/int64 演算 = **CPU とビット一致**。RendererTests `PlacementViabilityGpuTest` 5 本 maxDiff=0)。C# 参照 = `ZenEditor.Placement/Reference/*`(int/long のみ。既知値 4 個 + op 網羅がネイティブと一致)。レシピ = `PlacementRecipe.h`('PLRC'。C# `PlacementRecipeWriter` と同レイアウト)。テスト: `PlacementCookTests` 26 本(Debug/Profile 同一 golden hash `0xB471C0756EE5878D`)
| **L2.5 最小一貫動作** | 木 1 種・1 レイヤー・相 A/B・台帳(Delete/Move/Pin)・予算・16 B 出力・stream 投入。「焼く → 1 本移動・固定・削除 → 地形変更 → 差分再焼き」 | **差分再焼き == 全体再焼き(バイト一致)**。台帳が再焼き後も効く。Pin 拒否が動く | `PlacementBake`(tools)・`PlacementOverrides`・`PlacementIncrementalTest`。**台帳 CLI + 副作用書き戻し 実装済 2026-09-15**: `zen placement.override <level> --op delete\|move\|pin (--id <candidateId> \| --near x,y,z) [--to x,y,z] [--scale S] [--yaw deg] [--product <path>]` / `--list` / `--clear <id>\|all`(§6.5。`ZenEditor.CLI/Handlers/PlacementOverrideHandler.cs`・product 読み手 `ZenEditor.Placement/Recipe/PlacementProductReader.cs`)。`zen bake-placement` は焼いた後に副作用を地形へ書き戻す(`--no-write-terrain` で抑止): 焼きホストが `<out>.occupancy`(u8 1 m 格子)と `<out>.rootpatches`(u32 count + {x,z,radius,height,layerIndex}。`ZenBakePlacement` 末尾引数)を書き、ハンドラが `TerrainAsset.PlacementOccupancy` bulk と Kind=Patches 生成層 "Placement Root Patches" + `Patches[]`(Tag `placement:<layer>`・Additive 円・HalfSize=radius・Falloff 0.5)を入れ替え、バイト一致なら書かず、変化があれば同一 AssetId で保存 → runtime 配置へ再 cook。**契約(§10)**: 書き戻した占有/パッチは**次の**焼きの WorldData 入力(2 周目は回さない。同入力なら 2 回目で安定)。テスト: `ZenEditor.Tests/Placement/PlacementProductReaderTests.cs`(合成 product 1 セクタ 2 個体・raw 往復・占有寸法・yaw パック)。残 = Pin 拒否(予算超過)の検証・エディタ UI からの台帳操作 |
| **L3 実行時生成** | タイルキャッシュ・Density/Generate/Place の一般化・論理 mip 固定と保留・`FoliageScatterComponent` 互換 | 同条件 2 回で一致・カメラ往復で入れ替わらない(未常駐時も)。1 km² 草+落葉で < 0.5 ms | **実装済 2026-09-15(実機目視済)**: `BiomeAsset` を `BiomeCooker`(C# in-proc)が 'PLRC' product に cook → `ResBiome`(`BIOM`。Runtime tier の層だけ使う)→ `BiomeComponent`(生成半径/上限/seed/フェード/インポスタ)→ `BiomeRuntimeRenderBinder` が 1 レイヤー × 1 種 = `FoliageFeature` の 1 範囲(sourceMode 3)。`FoliageScatterGen.slang` `RuntimeTierCell`: footprint 格子(セル = 128/2^k m、density は採用確率にだけ効く)× viability 命令列(`ZnShaders.Placement.Viability`。WorldData は地形の GPU 行テーブル直読み)× 種 hash 区間 × BiomeId 層 × Occupancy 層(焼き個体の場所は置かない)× 傾斜制限 × 法線整列(nlerp)。CPU に個体なし。**タイルキャッシュは持たない**(毎フレーム決定的再生成 = 既存散布と同じ契約。WorldData は全ノード常駐なので §4.4 の保留規則は不要 = 後段のストリーミングと一緒に足す)。`FoliageScatterComponent` は同じ経路(sourceMode 0)のまま = 互換。テスト: RendererTests `FoliageGpuScatterTest.ViabilityModeAcceptsByProgramAndSpeciesInterval`(採用率 ∝ viability・種区間が互いに素な分割)。**実機**(Sandbox `PL_TerrainBaseline`): `B_Trees` に Runtime tier 層(sponza_71・footprint 4 m・density 300・傾斜 40°・法線整列 0.8)を追加 → 保存 → 地形 entity に `BiomeComponent`(半径 120 m)を付けると、`BiomeCooker` が cook-on-resolve で PLRC を作り、GPU 生成の個体が地形に沿って傾いて並ぶ(CPU 個体なし)
| **L4 焼き込み拡張** | 複数レイヤー・競合・子生成・親子整合つき予算・essential・品質 tier・衝突体登録・CLI | 2 回焼いてバイト一致。差分 == 全体。PIE で岩に乗れる(全品質設定で同じ) | **実装済 2026-09-15**: `PlacementBake.h/.cpp` = セクタ単位・チェッカーボード 2 相(相 A = はみ出し ≤ maxProtrusion、相 B = 8 近傍 A の最終集合を固定コライダ)・台帳の事前登録(Delete/Move は除外集合、Move/Pin は固定個体 = 予算に計上・落とさない)・候補 = footprint 格子 × 密度 × viability(順位 = priority↓ viability↓ id↑)・attempts 再試行・排他グループ(0 = 全体)・子生成(親側の children/childCount/childOffsetMax、子側 density = 親 1 個あたり期待本数、深さ ≤ 3)・予算(根個体を viability 昇順に部分木ごと落とす)・品質 tier/essential フラグ・`kPlacedFlagCollision`。差分再焼き = `HashPlacementSectorInput`(seed・レイヤー・台帳・セクタ ±1 テクセルの全 WorldData)→ dirty ∪ B 近傍 → `BakePlacementSectors`(前回結果は product の**厳密チャンク** `PlacedInstanceExactProduct` から復元)= **全体とバイト一致**(`PlacementIncrementalTest` ランダム編集列)。product = `PlacementProduct.h`('PLCD': 16B 個体 + ID 表 + 厳密表、セクタ = チャンク、型テーブル = meshGuid + essential/collision フラグ、Hard import にメッシュ)。焼きホスト = `Tools/PlacementBakeHost`(C ABI `ZenBakePlacement`: レシピ + cooked 地形 + 台帳 + 前回 product → product + 占有マスク)。CLI = `zen bake-placement <level> --biome … [--terrain …] [--out …] [--full] [--seed N]`。ランタイム = `ResPlacedInstances` + `PlacedInstancesComponent`(品質 tier で essential 以外を間引く)→ `PlacedInstancesRenderBinder` が型ごとに `FoliageFeature` の 16B レコードモード(sourceMode 2。位置量子化/smallest-three/f16 を CS が復元 = CPU に行列なし)、衝突 = `WorldPhysicsAttachment::TryBindPlacedInstances`(collision=Static の型を共有形状の Static Body に。**実機**: 959 個体 → 959 Body)。**実機目視済**(Sandbox `PL_TerrainBaseline` + `B_Trees`(sponza_276)= 斜面を避けて散布、差分再焼き 0 セクタ)。残: 子個体の相 B 越境、PIE で岩に乗る目視、複数品質設定の実機比較
| **L5 バイオーム + グラフ UI** | BiomeAsset・領域焼き・グラフ→2 バックエンド・ヒートマップ・バジェット地図 | GPU == CPU 許容差内。真上地図表示 | **実装済 2026-09-15(実機検証済)**: **エディタ** = `ZenEditor.PlacementEditor`: バイオームエディタ(BiomeAsset のレイヤー表・複製/並べ替え・子レイヤー・詳細パネル・Undo)と配置グラフエディタ(Nodify のノードグラフ・編集ごとに `PlacementGraphCompiler` で再コンパイルし、失敗ノードを赤表示・命令数/レジスタ/ハッシュを表示)。New Asset → Biome / Placement Graph。**2 バックエンド** = グラフ/プリセット → 命令列 1 本 → CPU 決定実装(PlacementCook)と GPU(`ZnShaders/Placement/Viability.slang`。L2 でビット一致を固定)。**真上地図(World Partition)** = 配置ツールバー(`IPlacementMapSource`、実装 = `PlacementMapSource`): (a) **Heat Map** = 選んだバイオームのレイヤーの viability を地形全体で評価(4 m/テクセル)して半透明で重ねる。評価は焼きホストの CPU 決定実装(GPU 版とビット一致なのでエディタは IPC なしで同じ値)、バイオームは編集中の内容を使う。(b) **Budget** = 焼き product のセクタごとの個体数で着色し、個体数・型数・固定個体数をラベル表示、レイヤーの `Budget.MaxPerSector` 超過を赤枠(焼きは予算で根個体を落とすので、超過は台帳の固定個体や essential が上回った時だけ)。native `ZenWritePlacementSectorStats`(PLST raw)→ `PlacementSectorStats` → `<product>.budget.json`。超過は焼き時に警告する(product を書く時点 = 保存時警告)。(c) **Bake / Bake Selection** = `PlacementBakeRunner`(CLI `bake-placement` と共用。保存済みアセットを読む)。**領域焼き** = 選択セルを覆うセクタだけ: native `SelectPlacementBakeSectors`(領域内の dirty か Force なら領域内全部 + 依存する相 B 近傍。領域外の dirty は inputHash が古いまま残り次回拾われる)。CLI は `--region minX,minZ,maxX,maxZ`。テスト: `PlacementCookTests` `RegionBakeLeavesDirtySectorsOutsideRegion` / `ForcedRegionBakeRebakesUnchangedSectors`(領域外は前回のまま・その後の全体差分焼きは全体焼きとバイト一致)、C# `PlacementMapOverlayTests`(PLST 往復・予算超過・budget JSON・領域の解釈・セクタのヒットテストと色・地図状態)、既存 `PlacementReferenceTests`(グラフコンパイラ)。**実機**(Sandbox `PL_TerrainBaseline` + `B_Trees`): CLI `--region 0,0,1,1` = 6 セクタ(領域 4 + 相 B 依存 2)→ 続く全体差分焼き 14 セクタ・959 個体。エディタの World Partition でヒートマップ(128×128)・バジェット(959 個体 / 4×4 セクタ / 最大 64)・地図からの焼き(0 セクタ再解決)を確認。**残**: 三角形数(メッシュ asset に三角形数の要約が無い)・バイオームエディタからヒートマップを開く導線・グラフエディタの選択セクタ viability プレビュー・焼きの進捗のセクタ着色・エディタ内での GPU ヒートマップ(ランタイム IPC) | `ZenEditor.PlacementEditor`(エディタ・`PlacementMapSource`)・`ZenEditor.Placement`(`PlacementBakeRunner`・`PlacementSectorStats`・`PlacementBudgetMap`)・`ZenEditor.WorldPartition`(オーバーレイ)・PlacementCook `SelectPlacementBakeSectors` |
| **L6 有限範囲層 + Patches/Splines + 副作用** | Occlusion(scanRange)・Water/Road/Object 距離場(R 打ち切り厳密 EDT)・パッチ・スプライン・rootPatch | 局所 EDT == 全体 EDT。道路沿いに植生が退く。木の下に岩が出ない | **cook/product/ランタイム露出 実装済 2026-09-15(実機目視未)**。純関数 = `TerrainCook/TerrainPatch.h`(パッチ/スプラインを Paint 層と同じ int16 差分 + ID + 重みへ焼く)・`DistanceField.h`(R 打ち切り厳密 EDT・Log/Linear)・`OcclusionBuild.h`(方向スキャン)。**cooker**(`Tools/TerrainCooker/main.cpp`): payload `Patches[]`(Shape/CenterX/CenterZ/HalfSizeX/HalfSizeZ/RotationDeg/CornerRadius/Falloff/Blend/Priority/HeightValue/MaterialId/WeightScale。m 単位 → テクセル換算)・`Splines[]`({Kind(Generic/Road/Water), Points[{X,Z,HalfWidth,Height,Shoulder,EmbankmentDrop}], Closed, Blend, Priority, MaterialId})を読み、`EditLayers[i].Kind` = Splines/Patches の層はその位置までの合成結果をベースに `RasterizeTerrainPatchLayer` で**生成**(1 層ずつ in-place 合成 = 一括合成と同じ演算列)。Occlusion = 2 m(factor 4 箱平均・`OcclusionDirections`/`OcclusionScanRange`)、DistanceRoad = Road スプラインのマスク → EDT(R = `RoadDistanceRange`)、DistanceWater = (`SeaLevelEnabled` かつ h ≤ `SeaLevel`)∪ Water スプライン → EDT(R = `WaterDistanceRange`)、Occupancy/DistanceObject = bulk `PlacementOccupancy`(1 m 格子 u8。焼き込み配置が書く)を ×2 持ち上げ / 1 m で EDT(R = 32 m)。粗い層は `UpsampleNearest`(WorldDataBuild.h)で 0.5 m へ持ち上げてから Slope と同じ `BuildTerrainWorldDataNodeLayer` でスライス/2:1 間引き。**product**: `TerrainNodeRecord` Field 11..22 = flow/occlusion/distanceWater/distanceRoad/distanceObject/occupancy/paint0..3/biomeId/biomeWeight chunk(全て 257² u8、kTerrainInvalidChunk = 層なし。wire 更新 = 全地形は再 cook)。写像は `TerrainNodeWorldDataChunk`/`SetTerrainNodeWorldDataChunk`(`TerrainWorldDataLayer` enum 14 層)。**ランタイム**: `ResTerrain::ReadNodeWorldData(layer)`/`HasWorldDataLayer`・CPU `TerrainWorldDataSlot`(16 スロット = `PlacementWorldDataLayer` と同値)・GPU 行テーブル `TerrainWorldDataRowGpu` 64B(16 SRV。`WorldData.slang` kTerrainWorldDataSlot* 追加。無い層 = SRV 無効 → Sample* が false)・`TerrainRenderResource` が全層を R8 per-node テクスチャで常駐(`TerrainNodeDesc::worldDataExtra[12]`)。**編集セッションは Slope/Curvature だけ再計算**し、有限範囲/大域層は触らない(再 cook が正本 = §4.3 の差分更新は cook 純関数 `Update*` で用意済みだが GPU/セッションへは未接続)。C#: `TerrainAsset.Patches/Splines/SeaLevel(+Enabled)/OcclusionDirections/OcclusionScanRange/RoadDistanceRange/WaterDistanceRange/WorldDataPaint[4]/BiomeIds/BiomeWeights/PlacementOccupancy`・`AddGeneratedLayer(kind, name)`・`AddProceduralLayer`。テスト: `TerrainCookTests`(DistanceField/OcclusionFlow/TerrainPatch)・C# `Cook_WithRoadSplineAndPatch_*`(道路下が平ら・DistanceRoad 0→単調→255・パッチ ID)。**残**: パッチ/スプラインのエディタ UI(今はアセットのリスト直編集)・セッション内の有限範囲層差分更新・Texture2DArray 化(rootPatch/`PlacementOccupancy` の書き戻しは L2.5 行 = `bake-placement` 実装済 2026-09-15) | `TerrainPatch.h`・`DistanceField.h`・`OcclusionBuild.h` |
| **L7 大域層 + 侵食 + 変位バッファ + 穴** | Flow(4 m 全体再計算 + 閾値 dirty)・Procedural 層・表面変位バッファの口・穴 | 侵食後に Flow に沿って植生が並ぶ(目視)。基準画像更新 | **実装済 2026-09-15(侵食は実機検証済)**: **cook 層** = Flow(`FlowBuild.h`。D8 累積 → log。4 m = factor 8 の `DownsampleHeightField` → `BuildTerrainFlow` → `UpsampleNearest`。`FlowChangedSectors` で閾値 dirty を出す口あり・配置側の接続は未)・Procedural 層(`EditLayers[i].Kind = Procedural` の bulk `EditLayerHeightDeltas[i]` を Paint と同じ保存差分として合成。`AddProceduralLayer` は Locked)・Paint0..3 = bulk `WorldDataPaint[000..003]`・Biome = `BiomeIds`/`BiomeWeights`(product/ランタイム露出は L6 と同じ Field 11/17..22)。**侵食 GPU ベイク** = `Renderer/TerrainErosionBake` + `Passes/TerrainErosion.slang`: LOD0 全体場(R32F)に液滴 → 熱侵食 → 差分化(R16_SINT)を数フレームで回す。液滴は**排他箱**のバッチ(箱 = 一辺 2·reach + jitter、reach = maxLifetime + ブラシ半径 + 2。1 スレッド = 1 箱、箱内の液滴は中央から出発して箱の外へ書かない = 場へ in-place・液滴 1 個の式は CPU 参照 `Erosion.h` と同じ。格子オフセットはバッチごとにハッシュ)。並列の加算カウンタは使わない(テクスチャ要素へのアトミック加算に頼った初版は質量が壊れた)。熱侵食 = gather のダブルバッファ(CPU と同式)。**駆動** = エディタのビューポートツールバー「Erode」→ `TerrainErosionBakeMsg` → `TerrainBrushSubsystem` がベイクを開始し、`TerrainErosionStatusMsg` で進捗、完了後に全セクタの差分を strokeId 最上位ビット付き `TerrainEditSectorDeltaMsg` で返す → エディタ `TerrainEditContribution` が Procedural 層 "Erosion"(無ければ作る)へ**加算**し Undo 1 段("Terrain Erosion")。ランタイムは物理高さ + Jolt Body を侵食後で更新し、編集セッションを張り直して表示を更新。侵食層の Undo/Redo はアセットにだけ反映(表示は保存 → 再 cook。ランタイムの編集セッションは Paint 層 1 枚だけを持つため)。**穴** = MaterialID 255(`kTerrainHoleMaterialId`): 物理高さ = FLT_MAX(cooker の physics chunk。Jolt HeightField の非衝突サンプル)、頂点生成は穴の頂点をパッチ内で主対角線上の穴の連なりの先頭へ畳む(3 頂点とも穴の三角形は面積 0)。**表面変位バッファの口** = `TerrainFeature::SetSurfaceDisplacement(heightSrv, flagsSrv, texels, centerX, centerZ, extent)` / `ClearSurfaceDisplacement`(窓内の頂点高さへバイリニアで足す。変更で cut 中の全ノードを再生成。CVar `r.Terrain.Displacement`)。書き手(雪・轍)は未。テスト: RendererTests `TerrainErosionGpuTest`(液滴: 質量 Σh 相対誤差 < 1e-4・CPU 参照との 16×16 ブロック相関 0.887・差分化 = `ErosionToLayerDelta` 一致 / 熱侵食: CPU との最大差 2e-6 m・穴不動)・`TerrainErosionPlanTest`(箱の排他と出発領域)・`TerrainFeatureGpuTest.HoleVerticesCollapseAlongDiagonal`・`SurfaceDisplacementAddsHeightAndClears`(+1.5 m / 解除とも誤差 0.00 mm)・C# `TerrainCookToolTests.Cook_WithHoleMaterialId_WritesNoCollisionPhysicsSamples`。**実機**(Sandbox `PL_TerrainBaseline`・1025² 場・液滴 200k + 熱 8): 進捗 8%→94%→完了、16 セクタ送信・物理 16 セクタ再構築、`terrain.probe (128,128)` 33.60 → 33.26 m(物理 == CPU 高さ)、エディタに Procedural 層 Erosion(非ゼロ 1,014,716 テクセル)、保存 → 再 cook → 再オープンで形状と物理高さが保たれる。観察: 斜面に液滴の堆積による細かな段々模様が出る(パラメータ既定値の見た目。調整 UI は未)。**残**: 侵食パラメータの UI(今は既定値の固定ボタン)・Wear/Deposition のペイント層出力・侵食後の Flow 目視と配置の再焼き連動・WorldData ペイントのブラシ IPC・表面変位の書き手 | `FlowBuild.h`・`Erosion.h`・`TerrainErosionBake`・`TerrainErosion.slang`・`TerrainVertexGen.slang`(穴・変位)・`TerrainBrushSubsystem`(侵食駆動)・`TerrainEditContribution`(Erosion 層) |

後段(本書の外): WorldData/セクタのストリーミング、地表合成 B、地形テッセレーション変位、草ブレード生成、高さ区間つき占有、非同期 compute、季節。

---

## 10. 罠(先回り)

- **決定経路に浮動小数を入れない**: lint で強制。「strict fp なら大丈夫」は採らない(コンパイラ構成に依存する)。Jolt も決定経路に入れない。
- **循環**: 配置物 → パッチ → 高さ → WorldData → 配置。契約 = 配置は「パッチ適用前」の WorldData を読む。2 周目は回さない。
- **競合の連鎖**: セクタ内は必ず全再解決。セクタ間は相 A/B の 1 ホップのみ。半径の足し算で再焼き範囲を決めない。
- **距離場**: JFA 不採用(近似)。R 打ち切りの厳密 EDT で局所 == 全体を保証する。
- **論理 mip の固定**: 常駐で mip を変えない。欠損時は保留。粗 mip 代替は表示専用。
- **台帳の適用順**: 事前登録が先。Place の後に当てない。Delete は子孫込み、Budget は部分木単位、Pin は予算に計上し超過は編集時に拒否。
- **候補 ID**: 格子は footprint のみで決める(density では変えない)。Move で ID 不変。footprint 変更は latticeVersion で明示的に破壊し移行ツールを通す。
- **`MeshletInstanceGpu` 128 B 凍結**: tint/seed/品質 tier/essential は並列配列。
- **編集レイヤーの wire**: ZTFS 既定値省略 = cooker 既定値と一致必須。層追加で wire version 更新 = 地形は再 cook。
- **ブラシ IPC**: 60 Hz の点列を 1 フレーム 1 メッセージに束ねる。readback 保存中の再ストロークは Document 側で直列化。
- **グラフ基盤の共有化**: `ZenEditor.Material/Model` を切り出すとき golden fixture(両言語)を壊さない。
- **schema.json**: 新 ZNCLASS は再生成必須。エディタ起動中は Profile ビルド。
- **はみ出し個体**: 相 A のはみ出しは隣セクタのチャンクにも AABB を登録しないと HZB カリングで消える。相 B のコライダ入力にも含める。
- **Runtime tier の限界**: 地表近似なので橋の下の草は誤配置し得る。初期版の対応範囲として文書化し、高さ区間つき占有の口だけ残す。

---

## 11. 検証(共通)

- 純関数は CPU 参照 + GPU 読み戻し一致(TerrainMorph / SurfaceCompose / FoliageScatterGen と同型)。決定経路は整数厳密一致、GPU 表示系は許容差。
- **差分 == 全体**: WorldData 各層(`WorldDataIncrementalTest`)・距離場(局所 EDT == 全体 EDT)・焼き配置(`PlacementIncrementalTest`: ランダム編集列)でバイト一致。
- **環境横断**: `PlacementDeterminismTest` を Debug/Profile・2 機種以上・Windows/Linux で CI 実行しバイト一致。
- 地形の見た目は `Docs/Baselines/Terrain/` の FLIP ゲートを継続。編集レイヤー・穴・侵食は基準を更新して凍結し直す。
- 配置: 「セクタ境界で重複/欠落なし」「排他グループで交差なし(固定小数の交差判定)」「台帳が再焼き後も効く」「Pin 超過拒否」「全品質設定で essential の集合が同一」を固定。
- 実機: `PL_*` に地形 + バイオーム 2 種 + レイヤー 5 本。カメラ往復(未常駐タイルを含む)で入れ替わらないことをスクリーンショット比較。

---

## 12. 参考資料(概念参照のみ)

- Snowdrop / Avatar: Frontiers of Pandora — "Upgrading the Snowdrop Engine for the Massive World of Avatar"(GDC 2024)https://gdcvault.com/play/1034412/ ・ Massive blog "Crafting Pandora's Breathtaking Landscape with Snowdrop"
- Far Cry 5 — "Procedural World Generation of Far Cry 5"(GDC 2018)https://www.gdcvault.com/play/1025557/
- Unreal Engine — Landscape Edit Layers / Landscape Patch System / PCG Generation Modes / PCG GPU Processing(GPU スポナーに衝突・ナビ・RT が無いのは**現行実装の制約**として参照)/ PCG Biome Core / Procedural Vegetation Editor(dev.epicgames.com、5.6〜5.8 版)
- Sucker Punch — "Samurai Landscapes"(GDC 2021)https://gdcvault.com/play/1027352/ ・ "Procedural Grass in Ghost of Tsushima"(GDC 2021)・ "Ghost of Yōtei tech deep dive"(PlayStation Blog 2025-10)
- Ubisoft — "Rendering Assassin's Creed Shadows"(GDC 2025)https://gdcvault.com/play/1035526/
- Jolt Physics — 決定性の条件(同一バイナリ/構成が前提。クロスプラットフォームは専用ビルド設定が必要)。本書では焼きの決定経路から Jolt を外す根拠として参照
- Guerrilla — HZD の配置/植生講演は `HorizonZeroDawn_GraphicsGap.md` §2-2/§2-3(共通項の 1 例)
