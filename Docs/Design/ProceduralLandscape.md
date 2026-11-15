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
| Relief(§13.19) | cook 派生(高さ − 半径 `ReliefRadius` の正方窓の平均。累積和。128 中心 ±`ReliefRange`) | R8 | 0.5 m | 有限(ハロ = radius) | 尾根・丘の上 / 谷・窪地(坂の向きに無関係) |
| SunExposure(§13.19) | cook 派生(1 日の太陽の弧 `SunSamples` 個 × max(0, n·L) × 日向。水平線走査 `SunScanRange`) | R8 | 2 m | 有限(ハロ = scanRange + 1) | 日向・日陰の植生、雪 / 乾燥の偏り |
| Wind | cook 派生(地形勾配からの風向近似)or ペイント | RG8 | 2 m | 局所(ハロ 1)/ペイント | 風下の植生傾き・種選択 |
| Distance: Water / Road | 派生(スプライン層・海面高度から **R 打ち切り厳密 EDT**) | R8(m の対数) | 1 m | 有限(ハロ = R) | 岸辺・道端 |
| Distance: Object(占有マスク) | 焼き込み配置の**最終集合**から生成(§6.3 手順 6)。**Runtime tier 専用の入力** | R8 距離 + R8 占有 | 1 m | 有限(ハロ = R) | 草の排他(地表近似) |
| Paint[N] = **名前付き属性**(§13.11) | ブラシ。プロジェクトの属性表(プロジェクト設定 `Config/Terrain.toml`)が 4 スロットに名前と型(Weight / Id / Vector2 = 2 スロット)を付ける。既定 Density / Wear / Variation / Custom | R8 × 4 | 0.5 m | 局所(ハロ 0) | 意図の直接指定(配置グラフは名前で参照) |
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
**GPU 常駐の形(2026-09-27 実装)**: `TerrainRenderResource` は層(WorldData スロット 0..15)ごとに **Texture2DArray(257² × ノード数。スライス = ノード)** を 1 本持つ(`LayerTexture(slot)`)。
ノードの `TerrainNodeRenderResource::slice` が全層共通のスライス、`*Srv` はその 1 スライスだけを見る Texture2DArray ビュー = 行テーブル(`TerrainWorldDataRowGpu`)の契約は不変で、
読み手(`WorldData.slang` の `TerrainWorldDataLoad`・頂点生成・地表合成・viability)は `Texture2DArray<float>` として view 内 slice 0 を Load する。編集セッションは配列を 1 回 import して
`RGTextureSubresourceRange::Slice(node.slice)` で読み書きする(RG はサブリソース単位で状態を追う)。読み戻し/upload は `arraySlice = node.slice`。
理由 = 世代切り替えの生成コスト(368 リソース → ≤16。ResourceGenerationSwap.md §0.4)と、後段のストリーミング(常駐/退避 = スライスの付け替え。読み手は行テーブルの SRV 差し替えだけで気づかない)。
今は全ノード常駐で slice = ノード index。ストリーミング時は配列を RenderTerrainSystem のプール(容量 = 予算)にし、スライス割り当て + 行テーブル書き換えを常駐マネージャが行う(読み手・編集セッションは変更なし)。
- **論理 mip**: 配置レイヤー(焼き・実行時とも)が読む各層の mip は cook 定数(footprint から決める)。常駐状況で変えない。
- 実行時(Runtime tier)は、タイルの生成に必要な層 × 論理 mip が常駐していない場合、**そのタイルの生成を保留し既存結果を維持**する(粗 mip での代替生成はしない = カメラ往復で個体が入れ替わらないため)。常駐マネージャは生成半径内の論理 mip を最優先で常駐させる。
- **表示用**(地表合成・デバッグ表示)は粗 mip 代替を許す。配置用と表示用は常駐要求の種別を分ける。
- 予算: 層ごとの解像度(表)で 32 km² の全層全段 ≈ 0.6 GiB(0.5 m 層 3 枚 × 128 M texel × 1.33 + 2 m/1 m/4 m 層)。GPU 常駐はカメラ周辺の必要セクタのみ、上限 = CVar `r.Terrain.WorldData.BudgetMB`(既定 256)。超過時は生成半径を縮める(粗 mip へ退避しない)。最大面積の目安 = 64 km²(セクタ 4096 個・product 索引は 16 bit)。

---

## 5. バイオームと配置レイヤー(recipe)

### 5.1 バイオーム(空間の意味)と植生セット(何が生えるか)— 2026-09-28 分離(§13.18)
- **バイオーム** = 空間の意味(森・湿地・草原…)。**プロジェクトのバイオーム表**(`Config/Biomes.json`、`ZenEditor.Terrain.TerrainBiomes`)が
  `{ Attribute(格納する Id 属性), Biomes[]: { Name, Id 1..254, Color, Description } }` を持つ。値は WorldData の u8 に ID で塗る(0 = どのバイオームでもない)。
  格納 = 属性表の **Id 属性**(例 Ecotope = Paint1)= ブラシ・ボリューム・`terrain.paint --biome` がそのまま使える。空 = 専用 BiomeId 層(塗る道具なし)。
- **植生セット** `VegetationSetAsset`(型の正典名は保存互換で "Zen.Biome" のまま。ランタイムの `ResBiome` / `BiomeComponent` も据え置き)
  = `{ name, biome(名前。空 = どこでも), colorRamp(tint), windProfile, layers[]: PlacementLayer }`。同じバイオームに複数のセットを重ねられる。
- 解決 = cook / 焼きで名前 → 格納層 + ID(`TerrainBiomeTable.Resolve`)→ recipe のレイヤーごとの `biomeId` + `biomeLayer`(v2)。
  焼き(`BiomeAllows`)と実行時生成(`FoliageScatterGen`)が**最近傍テクセルの一致**で判定(ID は補間しない)。
  指定があるのに格納層が無い = 値 0 = 置かない(「塗る前は全域に生える」を作らない)。無い名前 = cook / 焼きのエラー(黙って「どこでも」にしない)。
- 未: 重なりの priority・境界の blendRange + ノイズ(旧 BiomeAsset の欄は読んでいなかった = 削除)・BiomeWeight 層の書き手・スプライン / ボリュームを「バイオーム領域」として持つ専用 UI(今はボリュームの `--biome` / 塗り)。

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
| 植生セットエディタ(旧バイオームエディタ) | VegetationSetAsset のバイオーム(表から選ぶ)+ レイヤー表(種・viability プリセット or グラフ・footprint・予算・essential)。viability ヒートマップ(GPU バックエンド)を真上地図へ重ねる。 |
| 配置グラフエディタ | Nodify(マテリアルと共有基盤)。プレビュー = 選択セクタの viability 画像。 |
| 焼き | 「Bake Placement」(dirty セクタ + 依存)/ CLI。進捗はセクタ地図に着色。焼き個体の選択・削除・移動・固定 → 台帳。Pin が予算を超える場合は拒否して理由を表示。 |
| バジェット | セクタごとの個体数/型数/三角形数/固定個体数を真上地図に着色。上限超過は保存時警告。 |
| 侵食 | Procedural 層の「Bake Erosion」。結果は層としてオン/オフ可。 |

### 8.1 地形ブラシ UI の段階計画(2026-09-25 起草。段階 1〜4 + レイヤー削除 + 追加機能 実装済・実機確認済 2026-09-26。次 = 段階 5)

見栄えより先に「どこを・どの層に・どれくらい塗るか」が見えて、結果が保存/Undo/再読み込みで崩れないことを固める。UI を足す前に、書き込み先の決め方(今は適用時に暗黙決定)と表示・保存・Undo の整合を直す。

| 段 | 範囲 | 完了条件 |
|---|---|---|
| 1 | ブラシ円(ランタイム描画)+ 現在の書き込み先の表示 | 円の中心/半径/内側平坦部が実際のスタンプと同じ値から出る。書き込み先の層名(または「書けない理由」)が常に見える |
| 2 | 地形モード + Tool Settings パネル + 書き込み先の**明示選択**(§8.2)| **選んだ Paint 層へ、見えているブラシ範囲で彫れて、Undo と保存・再読み込みまで正しく戻る**。加えて (a) ランタイム再起動/再接続後も表示が一致(initial の二重適用なし)、(b) 2 枚の Paint 層を行き来して彫り、別層のストロークを Undo しても表示・物理・アセットが一致 |
| 3 | 層の可視・ロック・alpha・並べ替え(編集レイヤーパネル)| 各操作の直後に表示 == 保存 → 再 cook の結果(§8.2 (e) の base 補正で追従) |
| 4 | Smooth / Eraser(= その層の差分を 0 へ戻す)| CPU 参照(`BrushApply.h`)と GPU の一致テスト。Eraser 後の保存差分が 0 に戻る |
| 5 | WorldData Paint + 値のヒートマップ | 先に**属性定義**(名前・型 = 連続値/ID/ベクトル・値域・用途・表示色)を決める。今の枠は `TerrainAsset.WorldDataPaint` u8 × 4 固定。共通パネル + 属性の型ごとに操作を変える |

- **Erode はブラシ一覧に置かない**。ドラッグ操作ではなくベイクなので、Tool Settings の「生成・ベイク」節に進捗と出力先層("Erosion")と一緒に置く。
- エディタ全体の追加(VCS ロック表示・検証ログ・スナップ・カメラブックマーク・コマンドパレット = 既存 `SearchPalette` を足場)は本計画の外。

### 8.2 段階 1〜2 の契約

**現状の問題(2026-09-25 時点のコード)**
- 書き込み先は `TerrainEditContribution.ApplyStroke` が**適用時**に `ResolveBrushLayer`(最初の非ロック Paint 層、無ければ "Sculpt" を自動作成)で決める。ランタイムから届く `layerIndex` は捨てている。選択 UI を付けると、ストローク中/受信待ちに選択が変わったとき別の層へ書き戻される。
- ランタイムの `TerrainEditSession` は **Paint 層 1 枚**だけを持つ(base = 物理高さ − α·u·D0、delta = その層)。`TerrainBrushToolMsg.layerIndex` が変わってもセッションは張り直されず、新しい層の initial も送られない。
- セッション外の層(侵食 "Erosion" 等)の Undo/Redo は表示へ届かない(アセットだけ。本表 L7 行の既知制限)。

**(a) 層の識別 = `TerrainEditLayer.Id`(Guid)**
- IPC の `layerIndex` を廃止し `layerId`(Guid)に置き換える: `TerrainBrushToolMsg` / `TerrainEditSessionBeganMsg` / `TerrainEditSectorDeltaMsg` / `TerrainEditUploadDeltaMsg`。侵食結果は `layerId = 空`(strokeId の `kTerrainErosionStrokeIdBit` で区別済み。`kTerrainErosionLayerAuto` は削除)。interop 版を上げる。
- ランタイムは層構成を知らない(cooked は合成済み)ので、`layerId` は**反響するだけ**。エディタが id → 層実体を引く。

**(b) 選択はエディタの状態、書き込み先はセッションの属性**
- 選択 = `ViewportService.TerrainBrush.LayerId`(地形アセットごと)。暗黙の自動選択・自動作成を廃止する。モードを開いたときの初期値だけ「最初の書ける Paint 層」を**選択状態として表示**し、適用時に決め直さない。書ける層が無ければブラシは無効で、パネルに「Paint 層を追加」を出す。
- **書ける条件** = `Kind == Paint && !Locked && Visible && HeightAlpha != 0`。Visible を要るのは、cooked に入っていない層の D0 を `SetInitialDelta` が base から引くと表示が狂うため。alpha 0 は彫っても何も見えないため。書けない層を選んだ場合は別の層へ切り替えず、`canWrite = 0` とその理由を表示する。
- `TerrainBrushToolMsg` に `canWrite` を足す。ランタイムは `canWrite = 0` の間、円を「編集不可」の色で描き、ストロークを始めない(エディタが受信後に捨てる方式だと、ランタイムの画面だけ彫れて保存されない差分が残る)。

**(c) ストローク開始時に固定する(ランタイム側)**
- セッションは (地形, layerId, heightAlpha, heightUnit) に束縛する。base = 物理高さ − α·u·D0 は物理高さに入っている α でしか成り立たないので、**エディタは α/単位/可視を変えるとき先に寄与の差を (e) の補正で送る**(段階 3)。補正は読み戻し待ちを立てるので、張り直しは物理高さが新しい α に揃ってから(= 表示は変わらない)。※段階 1 では補正が無かったため α/単位を開始時に固定していた。ツール状態の layerId/α/単位が変わったら:
  - ドラッグ中、または読み戻し待ち(`_pendingReadbackFrames > 0`)の間は**保留**する。現在のストロークは開始時の層のまま終わる。
  - 待ちが無くなった時点で `EndSession` → `EnsureSession`(新しい層の α/u)→ `TerrainEditSessionBeganMsg{ layerId }`。書き込み先なし(layerId 空)でもセッションは張る(円の表示に地形の高さが要る)。base は物理高さ(それまでの全ストロークの合成結果を含む)− 新しい層の α·u·D0 なので、張り直しても表示は変わらない。侵食完了時の張り直しと同じ経路。
- `TerrainEditSectorDeltaMsg.layerId` = **セッションの** layerId(ツールの現在値ではない)。

**(d) エディタの書き戻し**
- `ApplyStroke` はメッセージの `layerId` で層を引く。見つからない(削除済み)場合は捨てて警告する(別の層へ落とさない)。
- ストローク開始後にロック/非表示になった場合は**適用する**(開始時点では正当な編集。ロックはそれ以降に効く)。ログは Info。
- `SendInitialDeltasAsync` は `SessionBegan.layerId` の層の差分を送る(現在の選択ではない。選択とセッションは一時的にずれ得る)。
- Undo 記録は今どおり層実体(`SectorEdit.Layer`)で持つ。

**(e) セッション外の層の変化 = base 補正**
- 高さ合成は加算(§3.2: h = base + Σ α·u·D)なので、セッション外の層 A が変わったら、その寄与の差を base に足せば表示が追従する。新メッセージ `TerrainEditBaseAdjustMsg{ sessionId, sectorX, sectorZ, offsets: float32 257²(m) }` を足す。エディタが α_A·u_A·(D_after − D_before) を計算して送る(int16 差は範囲を超え得るので float)。ランタイムは base に加算 → dirty → 1 フレーム後に物理へ読み戻す(`_pendingReadbackFrames` と同じ規則)。
- 段階 2 で使うのは、別層のストロークの Undo/Redo と侵食層の Undo/Redo(L7 の既知制限もこれで解消)。段階 3 の可視/alpha 切り替え(寄与 ±α·u·D、(α′−α)·u·D)も同じメッセージで済む。ただし**セッション層自身**の α/可視の変更は (c) の張り直しで扱う。
- 精度: 加算順が cook と異なるので ulp 単位でずれ得る(`SetInitialDelta` と同じ扱い)。保存される差分はエディタの bulk が正本で、再 cook は source + 全層から作り直すので最終結果は変わらない。

**(f) ブラシ円(段階 1)**
- `TerrainBrushSubsystem` が、ツール有効かつホバーが地形に当たっている間、毎フレーム描画シーンへブラシ円の値を置き、GPU の `TerrainBrushRingPass` が描く(段階 4 の項。以前の DebugDraw の線は廃止)。ネイティブ埋め込み窓の上には Avalonia を重ねられない(airspace。`ViewportView.axaml` 冒頭)ため、エディタ側では描かない。
- **スタンプと同じ値から出す**: 中心 = `IntersectTerrain`(スタンプと同じ関数)、半径 r・硬さ h = `_tool.params`(IPC 値を丸めた後の値)。外周 = r(重み 0)、内周 = r·h(重み 1 の平坦部の端)= `TerrainBrushWeightSq` の定義そのまま。
- 円周は 64 分割し、各点の高さを同じ `TerrainHeightSampler` で取って地表に沿わせる(+数 cm 持ち上げ。depthTest あり + 隠れた部分を薄く depthTest なしで重ねる)。色は書ける / 書けない / ドラッグ中で変える。
- 制限: sampler は物理高さ(ストローク終了ごとに更新)を読むので、**ドラッグ中の円とヒット点はストローク開始前の面**に乗る。ブラシの作用は XZ 平面上で決まる(スタンプ = XZ + 重み)ので作用範囲とはずれない。ずれるのは円の高さだけ。ストローク終了後は追従する。ドラッグ中も追従させるなら、GPU の composed を読む円描画パスを別に作る(後回し)。

**(g) Tool Settings パネル(段階 2)**
- 地形モード = ビューポートツールバーのブラシトグル(ここにはトグルだけ残す)。ON の間、ドック可能な「Terrain」パネルに次の節を出す:
  - **対象**: 地形アセット名(`SessionBegan.terrainGuid`。ランタイムは World 内の最初の TerrainComponent を使う。複数地形の選択は範囲外)。
  - **書き込み先**: Paint 層の一覧(種類アイコン・状態)。書けない層はグレーにして理由をツールチップに出す。「Paint 層を追加」。
  - **ブラシ**: Raise / Lower / Flatten。
  - **ブラシ設定**: 半径 / 強さ / 硬さ / 目標高さ。
  - **生成・ベイク**: Erode、進捗、出力先層。
- 層の可視/ロック/alpha/並べ替えの操作は段階 3 で同じパネルに足す(段階 2 では表示のみ)。

**実装状況(2026-09-25)**: 段階 1 と、段階 2 の前提になる (a)〜(d)(f) を実装。
- IPC: `TerrainBrushToolMsg{ canWrite(Field 3), layerId(Field 13) }`・`TerrainEditSessionBeganMsg.layerId`(Field 6)・`TerrainEditSectorDeltaMsg.layerId`(Field 11)・`TerrainEditUploadDeltaMsg.layerId`(Field 7)。旧 `layerIndex`(各 Field 2/3/4)は欠番、`kTerrainErosionLayerAuto` は削除(侵食結果は layerId 空)。
- ランタイム `TerrainBrushSubsystem`: セッションは layerId に束縛し α/単位は開始時に固定(`SessionMatchesTool` = 層だけ比較)。不一致はドラッグ中・読み戻し待ちの間保留 → `EndSession`+`EnsureSession` で張り直し。押した時点で `CanStartStroke()` が偽ならそのドラッグはスタンプしない(`_strokeBlocked`)。層違いの Upload は捨てる。ブラシ円 = `DrawBrushRing`(描画シーンの `TerrainEditSession::SetBrushPreview` に値を置く。描くのは GPU の `TerrainBrushRingPass` = 段階 4 の項)。
- エディタ: 書き込み先の決め方 = `ZenEditor.Terrain/TerrainBrushTargeting.cs`(`Resolve`/`Check`/`Describe`/`UniqueLayerName`)。`TerrainEditContribution` は SessionBegan で地形を掴み `RefreshTarget`(ブラシ有効中は 0.5 秒ごとにも = 詳細パネルでのロック/可視/alpha 変更を拾う)→ `ViewportService.TerrainBrush{ LayerId, CanWrite, HeightAlpha, HeightUnit }` と `TerrainBrushTarget`(表示)。書き戻しはメッセージの layerId の層へ(見つからなければ捨てる・開始後ロックでも書く・自動作成しない)。initial は SessionBegan の層。ツールバー = 書き込み先の文言(書けないと赤)・「+ Paint 層」(Paint 層が無いときだけ)・Erode は区切り線の後ろへ分離。`AssetId.FromGuid/ToGuid` を追加(層 id の wire 変換)。
- テスト: `ZenEditor.Tests/TerrainBrushTargetTests.cs`(選択の保持・既定の選び方・理由・名前の重複回避・Guid 往復・書き戻しがセッション層へ/不明層は捨てて層を作らない/開始後ロックでも書く/Undo)。C# 全 1365 本・EditorRuntimeTests 緑。ランタイムの保留/張り直し/円は GPU シーンが要るので実機で確かめる(下の実機手順)。
- コマンド(`zen command invoke` / キーマップ / 段階 2 のパネルから同じ操作): `Terrain.ToggleBrush` / `Terrain.AddPaintLayer` / `Terrain.SelectNextPaintLayer`(書けない層も選べる)/ `Terrain.ToggleTargetLayerLock`(Undo 1 段)。書き込み先の文言が変わると Output Log に `地形ブラシ: …` を出す。
- **実機確認(2026-09-26・Sandbox `PL_TerrainBaseline` / `T_Saddle`・マウス注入)**: (1) ホバーで白い外周・内周(r·h)・中心の十字がカーソル位置に出る (2) ドラッグで盛り上がり、離した後の円は盛った面に沿う (3) `Terrain.ToggleTargetLayerLock` → 文言「ロック中・書けません」・円が赤・ドラッグしても彫れない(ランタイムログ「ストロークを始めません」) (4) Undo でロック解除 → Undo でストローク取り消し (5) `Terrain.AddPaintLayer` → 「Sculpt 2」を選択 → ランタイムが張り直し(1 本目の尾根は表示そのまま)→ 2 本目は Sculpt 2 へ (6) Sculpt 2 のストロークの Undo は表示へ反映、Sculpt(セッション外)の Undo はアセットだけ + 案内ログ(= (e) 未実装の既知制限) (7) `terrain.probe 128 100.3` が保存前 / 保存 → 再 cook 後 / ランタイム再起動後で 29.208496 m のまま(物理 == CPU・二重適用なし)。検証用アセットは確認後に元へ戻した。
**段階 2 の実装(2026-09-26)**:
- (e) base 補正: IPC `TerrainEditBaseAdjustMsg{ sessionId, sectorX, sectorZ, offsets: float32 257² }`。ランタイム `TerrainEditSession::AdjustBase` は CPU に `_base`(= lod0 − α·u·D0。SetInitialDelta で確定)と `_baseAdjust`(補正の累積)を分けて持ち、GPU の base = 両者の和(穴は穴のまま)= initial の再適用で補正が消えず二重にも引かれない。dirty + touched → 1 フレーム置いて物理/CPU 高さへ読み戻し。宛先はいまのセッションだけ(sessionId 0 / 別セッション / 侵食ベイク中は捨てる)。エディタ `TerrainEditContribution.RestoreGroup`: セッションの層 = 従来どおり差分の上書き、それ以外(別の Paint 層・侵食層)で**表示中**の層 = `TerrainBaseAdjust.BuildSectorOffsets`(α·u·(後 − 前)、矩形外は edge clamp)を送る、非表示の層 = アセットだけ。→ L7 行の「侵食層の Undo/Redo は保存 → 再 cook で表示」制限も解消。
- (g) Terrain パネル: `TerrainToolPanelView` / `TerrainToolPanelViewModel`(Details の隣のタブ `TerrainTool`。Window ▸ Terrain。ブラシを OFF → ON にすると `Window.Panel.TerrainTool` で前に出る)。節 = 対象(地形名・ブラシのトグル)/ 書き込み先(層の一覧を合成順に。可視・ロックのアイコン・α・種類・書けない理由、Paint 層の行クリックで選択、生成層は押せない)+「+ Paint 層」「ロック切替」/ ブラシ(Raise/Lower/Flatten)/ ブラシ設定(半径・強さ・硬さ・目標高さ)/ 生成・ベイク(侵食ベイク・出力先・進捗)。表示状態は `Viewport/TerrainToolState`(書き手 = TerrainEditContribution の `PublishLayers`、選択要求 = `SelectLayerRequested` → `SelectLayer`)。ツールバーはトグル + 書き込み先 + 「+ Paint 層」だけに減らした。
- (g') **構成の組み替え(2026-09-28・ユーザー指摘「Decima と比べてわかりにくい」+ Decima のスクリーンショット)**: Decima / UE と同じく「何に書くか → その一覧 → そのための道具 → 設定」の順にした。
  - 上部に **モード**(形 / 塗り / 配置 = `TerrainToolMode`。`SelectModeCommand`)。ブラシ ON 中はブラシの Target からモードが決まる(ツールバー等の外部変更にも追従)。ブラシ ON でモードを変えるとそのモードの基本の道具へ移る。
  - 書き込み先の一覧(節)がモードごとに入れ替わる: 形 = レイヤー(従来の行 + 「生成物: 道を追加 / 川を追加」+ 選択中のレイヤー)/ 塗り = 属性(`PaintTargets`。行 = 名前 + 型・スロット。押すと書き込み先)+「塗った値を表示(熱図)」/ 配置 = Foliage Painted を持つ Entity(`PlaceTargets`。押す = 選択 = 書き込み先。無ければ案内文)。
  - ブラシの道具はモードの分だけ: 形 = 選択 / 盛る / 削る / 均す / 滑らか / 消す、塗り = 選択 / 塗る / 消す、配置 = 選択 / 置く / 消す。**「消す」(塗り・配置)= ブラシの反転**(`TerrainBrushState.Invert` → `TerrainBrushToolMsg.invert` Field 22。ランタイムは押下時の Shift と排他的論理和 = Decima / UE の Inverse Value)。ブラシ設定に「反転」。道具の下に 1 行説明(`ToolHint`)、ショートカットはブラシ見出しのツールチップ。
  - 塗りモードに入ると熱図を自動でオン(自動で付けた分は出るときに戻す = Decima の Debug Paint)。
  - モード固有の節: 形 = 生成・ベイク / 塗り = 属性の定義を開く導線(定義そのものは Project Settings。§13.11)。
- (g'') **2026-09-30 ユーザー指摘の手直し**:
  - 属性の定義(プロジェクト共通の表)はパネルから **Project Settings ›「制作・cook」› 地形の属性**へ移した(`[SettingsUsage(Cook)]`。EditorSettings.md)。表そのものを**普通のプロジェクト設定**にした
    (`TerrainAttributeSettings` = `[SettingsFile(PerProject, FileName = "Terrain")]` + `ISettingsUIProvider` → `Config/Terrain.toml`。
    専用の JSON `Config/TerrainAttributes.json` は廃止・互換の読み込みもしない)。属性の `Id` は `IdText`(読み取り専用の行)として TOML に残る
    = 改名しても変わらない。通らない表は使わず直前の表のまま、理由はパネルに出る(`TerrainAttributes.LoadError`)。
    Project Settings で保存されると `IConfigService.Saved` で窓口(`TerrainAttributes.Current`)が読み直す。パネルは「属性の定義…」ボタンだけ。
  - ブラシのマスクは**テクスチャアセット**(`SoftAssetId<Texture2DAsset>`。ソース画素の R → u8。§13.13)。ファイル選択(PNG)はやめた。
  - **ブラシの道具はパネルが見えている間だけ**: パネルがタブの裏に回る / 閉じる(View が visual tree から外れる)と道具を「選択」へ戻す
    (`TerrainToolPanelViewModel.SetPanelShown`。ドッキングの付け替えで一瞬外れて戻るのは後回しの判定で無視)。戻しても道具は自動では戻らない。
    理由: パネルを隠すと道具の状態・設定が見えないまま、ビューポートのクリックがブラシに取られ続けて選択できなくなっていた。
    UE のランドスケープモード / Blender のスカルプトはモードが続く間クリックが塗りになるが、どちらもモードが常に画面(ツールバー / ヘッダ)に出ている。
    Zen ではその表示がパネルにしか無いので、道具をパネルの可視に結び付けた(Unity のテレインの道具がインスペクタに結び付くのと同じ考え方)。
  - テスト: UITests `TerrainPanelVisibilityAndSettingsTests`、C# `TerrainBrushMaskTests`。
  - テスト: UITests `TerrainToolPanelTests.Modes_SelectToolsAndTargets_LikeDecimaOrder`・`View_Mounts_...`(見えるタイル数 = 形 6 / 塗り 3)。実機: 3 モードの画面・塗る → 消すで Density 255 → 0(メモリ上のアセット)。
- テスト: RendererTests `TerrainEditGpuTest.BaseAdjustForOtherLayerMatchesCookCompose`(cook(base + A_old + B) で開始・B に束縛・A の変化を補正 → cook(base + A_new + B) との差 最大 3.8e-6 m、initial 再適用後も一致)。C# `TerrainBrushTargetTests` に 5 本(別層 Undo/Redo で ∓α·u·Δ を送る・非表示層/セッション層は送らない・edge clamp・パネルへの層一覧と選択・DockFactory に Terrain タブ)。
- **実機確認(2026-09-26)**: ブラシ ON で Terrain パネルが前に出る → Sculpt に彫る → パネルの「+ Paint 層」をクリック(Sculpt 2 が選択され張り直し)→ Sculpt 2 に彫る → パネルの Sculpt 行をクリック(張り直し)→ Undo(= セッション外の Sculpt 2 のストローク)で**表示から尾根が消え** `terrain.probe` 36.32 → 33.42 m(物理 == CPU)→ Redo で 36.323242 m に戻る → Save All → 再 cook(編集層 2)→ ランタイム再起動後も 36.323242 / 29.208496 m のまま。検証用アセットは確認後に元へ戻した。
**段階 3 の実装(2026-09-26)**: 層の可視・ロック・alpha・並べ替えの操作。
- 追従の仕組み = `TerrainEditContribution._appliedScale`(層ごとの「ランタイムの表示に入っている係数」= 表示中 α·u / 非表示 0 / 生成層 0)。`RefreshTarget` の先頭の `SyncLayerContributions` が今の値と比べ、変わった層の寄与の差 (新 − 旧)·D を全セクタぶん `TerrainEditBaseAdjustMsg` で送る(`TerrainBaseAdjust.BuildSectorOffsetsFromField`)。**パネル操作・詳細パネルでの直接編集(0.5 秒の見直しで拾う)・Undo/Redo が同じ経路**。ツール状態(α → 張り直し)より先に送る。取り直し = 地形の差し替え / 再接続(ランタイムの物理高さ = cooked = 保存済みの値とみなす)。
- セッション層も同じ式でよい: 非表示 = base から −α·u·D(合成は差分を足し続けるので打ち消し)、α 変更 = (α′−α)·u·D を足してから張り直し(新しい base = 物理高さ − α′·u·D0)。非表示のセッション層のストロークを Undo/Redo したときは差分の上書きに加えて −α·u·Δ を base へ(表示を変えない)。
- 並べ替え = `EditLayers` と 3 つの bulk 配列を同じ添字で入れ替え(Undo 1 段)。高さは加算なので表示は変わらない(生成層とマテリアル ID の結果は (i) のライブ cook)。生成層(Splines/Patches)の可視/alpha は差分を持たないので補正を送らない((i) のライブ cook)。層の削除は未対応(削除前の差分が要る)。
- UI = Terrain パネルの層の行 [表示][ロック][名前(クリックで書き込み先・種類はツールチップ)][α(−1..1)][▲][▼]。操作は `TerrainToolState.RequestLayerOp` → `ApplyLayerOp`(1 回 = Undo 1 段)。行は並びが同じ間は使い回す(α の入力中に行を作り直さない)。`Terrain.ToggleTargetLayerLock` も同じ経路。
- ランタイム: `SessionMatchesTool` を層 + α + 単位に戻した。
- テスト: C# `TerrainBrushTargetTests` に 6 本(可視の切り替えで ∓α·u·D と Undo・alpha 変更で (α′−α)·u·D・詳細パネルの直接編集を拾い 2 回目は送らない・非表示のセッション層の Undo で打ち消し・並べ替えは bulk も入れ替えて補正を送らない・生成層は送らない)。
- **実機確認(2026-09-26)**: 2 層(Sculpt / Sculpt 2)に尾根を彫った状態で、パネルの目のアイコンをクリック → Sculpt(セッション外)の尾根が消える 29.21 → 26.57 m、Sculpt 2(セッション層)も消える 36.32 → 33.42 m・円が赤(書けない)→ Undo 2 回で両方戻る → Sculpt 2 の α を ▼ で 0.9 → 36.03 m(= 33.419 + 0.9 × 2.904)・読み戻し後に張り直し → そのまま彫れる(38.04 m)→ Sculpt を ▼ で下へ(高さ不変)→ Save All → ランタイム再起動 → エディタ再起動でも 29.208496 / 38.043457 m のまま(= α 0.9 での彫りが cook と一致)。検証用アセットは元へ戻した。

**Terrain パネルの作り直し(2026-09-26。UE / Decima と比べて分かりにくいという指摘を受けて)**:
- 構成(上から。**詳細パネルと同じ「見出し(コンポーネント)→ カテゴリ」**・見出しはシェブロンで畳める): 対象の地形 → **道具**(タイル: 選択 = ブラシ OFF / 盛る / 削る / 均す / 滑らか / 消す。枠つきアイコン + ラベル、選択中はアクセント色。選択以外を押す = ブラシ ON + その種類 + カテゴリ「ブラシ設定」= 既存の詳細パネル)→ **レイヤー**(見出しの右端に + / ↑ / ↓ / ゴミ箱 = 編集中のレイヤーに効く・↑ = 1 つ後に適用(添字 +1)。行は**上ほど後に適用**= `EditLayers` の逆順・**アウトライナーと同じ塗り**(ゼブラ・ホバー・選択色 = 編集中)と同じ目のトグル。行 = [目][錠(ロック中だけ明るい)][種類アイコン(ペン = Paint / 歯車 = 生成物)][名前 + 状態]。名前は 生成物・侵食 = 水色(アウトライナーの派生行と同じ)/ 非表示 = 薄い斜体。行クリック = 編集中のレイヤー。**操作はアウトライナーと同じ**: 右クリック = メニュー(Rename / Delete / Show・Hide / Lock・Unlock / Move Up・Down / Add Paint Layer。対象 = 右クリックした行・その行を選んでから開く)・F2 = 編集中のレイヤーの名前をその場編集(Enter / フォーカスアウト = 確定・Esc = 取消・Undo 1 段)・Delete = 削除(F2 / Delete はレイヤー一覧にフォーカスがある間だけ = `ui:InputScope.Name="TerrainLayers"`)・行をドラッグ = 並べ替え(4 px 動かしたらドラッグ・挿入位置に線・任意の位置へ 1 回で動かす = `MoveLayerTo`・Undo 1 段・Esc で取消)。名前は詳細パネルに出さない(一覧で変える)。登録 = `TerrainLayerCommandsContribution`(アウトライナーの `OutlinerContribution` と同じ形)。描けない状態なら状態を警告色 + カテゴリ「選択中のレイヤー: 名前」)→ **生成・ベイク**(既定で閉じる)。ツールバーはトグル 1 つだけ。見出し・シェブロン・目・行の塗りは `ZenEditor.UI/Themes/EditorGroups.axaml` が単一の真実(詳細パネル・アウトライナーの目も同じファイルを StyleInclude)。
- **数値は既存の詳細パネルを流用**(`ConfigReflector.BuildSchema` + `NativeTarget` + `DetailPanelViewModel.SetObject`。前例 = レベル設定ページ)。ブラシ設定 = `Viewport/TerrainBrushSettings`(`[DisplayName]`/`[Description]`/`[Min]`/`[Max]`/`[UIMin]`/`[UIMax]`・Undo なし = ツールの状態。`ValueChanged` → `SetTerrainBrush`、外からの変更 → `CopyFrom` + `RefreshValues`)。選択中のレイヤー = `TerrainLayerProperties`(`TerrainEditLayer` の中継。Id/Kind を出さない・Undo あり。`ValueChanged` → `TerrainToolState.NotifyLayerEdited` → dirty + `RefreshTarget`(= 寄与の差の base 補正)。Undo は `IUndoRedo.Changed` で RefreshTarget)。
- **出し分けは表示条件の属性を足さず、パネル専用の customization**(`Details/TerrainToolDetails.cs`。前例 = UiLayoutEditor の `DetailCustomizationRegistry` をパネルごとに渡す形): ブラシ = 均す以外で目標高さを隠す(種類が変わったらパネルが `Refresh`)。レイヤー = 見出し「選択中のレイヤー: 名前」・「レイヤー(詳細)」(高さの単位 / マテリアルの効き)は既定で閉じる・生成物(Splines/Patches)は不透明度と詳細を隠して「変更は自動で cook し直して反映」の案内行・Procedural は「ブラシでは描けない」の案内行。
- 詳細パネルに `IsSearchVisible`(init・既定 true)を足した(数行の埋め込みを 2 つ並べるので検索欄を出さない)。
- 用語: 書き込み先 → 「編集中のレイヤー」、α → 「不透明度」、生成層 → 「生成物(手描き不可)」、書けない → 「描けない」。
- ショートカット: `[` / `]`(ツール捕捉中のビューポート)→ `IViewportClient::PendingEditorCommand::TerrainBrushSmaller/Larger` → `EditorCommandMsg` → `Terrain.BrushRadiusDown/Up`(×1/1.25 / ×1.25、0.25..256 m)。Shift+ドラッグ = 盛る ⇄ 削る(押した時点で `IViewportClient::IsToolInvertHeld` を固定。均すは不変)。
- テスト: UITests `TerrainToolPanelTests` 3 本(ブラシ設定の出し分けと双方向の同期・レイヤー詳細の追従/生成物で不透明度を隠す/Undo・View のマウント)= 詳細パネルは行を作るときに Avalonia の Control を作るので headless(`[AvaloniaFact]`)でしか動かない。C# `TerrainBrushTargetTests.BrushRadiusCommands_ScaleWithinRange`。
- 実機確認(2026-09-26): タイル「均す」で目標高さの行が出る・「選択」でブラシ OFF(ツールバーのトグルも連動)・`]` × 3 で半径 8 → 15.625 m(円と詳細パネルが追従)・盛るのまま Shift+ドラッグで 26.57 → 23.71 m(削れる)→ Undo で戻る。

**段階 4 + レイヤー削除 + 地形編集の追加機能(2026-09-26)**:
- **Smooth(滑らか)/ Erase(消す)**(`TerrainBrushMode` 3 / 4。CPU 正本 `BrushApply.h` と `Passes/TerrainBrushApply.slang` が同式・同順)。Smooth = 合成後の高さを周囲 (2r+1)² サンプルの**ストローク前の合成高さ(composed)の平均**へ k·s で寄せる(r = `TerrainBrushSmoothRadiusFor` = ブラシ半径の 1/4 をサンプル数に・1..8。当初 5×5 固定は 8 m のブラシで縁が少し丸まるだけだった)。隣のセクタの composed は bindless(`neighborSrv0..8`)で読み、ブラシパスで `builder.Read` を宣言(後段の合成が書く = 読み → 書きの順序)。共有境界のサンプルは両セクタで同じ近傍を読む = 継ぎ目なし。穴は平均から除き、中心が穴なら触らない。Erase = 差分を d − d·k·s で 0 へ寄せ、**0 方向の切り捨て**(±0.5 の丸めだと ±1 が残り続ける)。強さの意味は 盛る/削る = m、滑らか/消す = 割合(0..1)。
- **レイヤーの削除**: `TerrainAsset.TakeEditLayer` / `InsertEditLayer`(層 + 同じ添字の 3 bulk を外す / 戻す。短い bulk 配列は null で埋める)を足した。削除 = 表示に入っている寄与(`_appliedScale`·D)を base から引いてから外す、Undo = 同じ位置へ戻して足し直す。消した直後の同じ層宛ての読み戻しは黙って捨てる(`_deletedLayerIds`)。パネル = レイヤー見出しのゴミ箱(選択中のレイヤー)/ `Terrain.DeleteTargetLayer`。
- **どのレイヤーも選べる**(生成物・侵食も)。描けない層は `TerrainBrushBlockReason.NotPaint`「生成物・描けません」を出す(黙って別の層へ移らない)。セッションは選んだ層に束縛してよい(加算なので base 補正と張り直しがそのまま成り立つ)。
- **Paint レイヤー追加の Undo**(外して元の書き込み先へ / Redo で同じ層を戻す)。
- **均す = 開始点の高さ**(既定。UE / Decima と同じ): `TerrainBrushToolMsg.flattenFromStart`(Field 11)。押した時点の交点の高さを目標にする。オフなら目標高さ(ワールド Y)。あわせて**目標高さを地形ローカルへ変換**するよう直した(合成 = 地形ローカルの高さなのに、ワールド Y のまま比べていた = 地形 entity を上下に動かすとずれる潜在不具合)。パネル = 「開始点に均す」(均すのときだけ)、目標高さは均す かつ オフのときだけ(customization)。
- **選択中の地形を対象にする**: `SceneSyncSubsystem::SelectedEntities` を足し、`TerrainBrushSubsystem` は選択中のエンティティに TerrainComponent があればそれを優先(無ければ従来どおり最初の地形)。選択が別の地形へ移ったらドラッグ・読み戻し待ちが無いときに張り直す。侵食ベイクも同じ規約。IPC 変更なし。
- **侵食パラメータの UI**: `Viewport/TerrainErosionSettings`(雨粒の数・削る強さ・積もる強さ・崩落角(度 → tan)・崩落の回数・乱数シード / 「侵食(詳細)」= 慣性・運搬量など)を「生成・ベイク」の詳細パネルで編集 → `ZenEditor.Ipc.TerrainErosionBakeOptions` → `SendTerrainErosionBakeAsync(options)`。侵食ベイクのボタンは枠と塗り付き(平たいボタンは文字に見える)。
- テスト: RendererTests `TerrainEditGbvTest.SmoothAndEraseMatchCpuReference`(入力 = GPU の読み戻し。Smooth / Erase とも GPU == CPU 差 0、筆圧 1・強さ 1 の Erase で内側が 0)・`SmoothReducesRidgeRelief`(平面の突起 2.0 → 0.30 m)。C# `TerrainBrushTargetTests` +6(削除と Undo/Redo・非表示層の削除は補正なし・Take/Insert の往復・追加の Undo・侵食パラメータの変換・生成物の選択)。UITests `TerrainToolPanelTests`(開始点に均す と目標高さの出し分け・消すのタイル・侵食の詳細)。
- **実機確認(2026-09-26)**: 盛る 26.57 → 29.21 m → 滑らか 3 回で 28.67 m(縁が丸まる)→ 消す で 26.572266 m(元の値ちょうど)/ 「+」で Sculpt 2 → 彫る 36.32 m → ゴミ箱で 33.42 m → Undo で 36.32 m / 均す(開始点 33.4289 m)で尾根が 33.432 m へ / 侵食ベイク(パネルから)36.32 → 35.67 m → Undo で ±5 mm 以内に戻る(下記)/ 地形を選択した状態で彫れる(張り直しなし)。
- **侵食の丸めを表示と揃えた(2026-09-26)**: 以前はランタイムが丸める前の侵食後の高さを物理 / 表示へ書き、エディタへは int16 に丸めた差分を送っていた = 侵食の Undo 後に最大 ±半単位(±5 mm)残った。`FinishErosion` は物理へ **侵食前 + 単位 × 丸めた差分** を書く(= 保存 → 再 cook と同じ値)。あわせて差分の単位 = Erosion レイヤーの **不透明度 × 高さの単位**(エディタ `TerrainEditContribution.BakeErosion` が計算して送る。以前は 0.01 固定 = レイヤーの設定を変えると保存後の形がずれた)。非表示 / 不透明度 ≤ 0 の Erosion レイヤーには焼かない。実機: 侵食 → Undo で 26.572266 / 33.418945 m(侵食前ちょうど)→ Redo で侵食後ちょうど。
- **ブラシ円を GPU で描く(2026-09-26)**: `Renderer/Private/Editor/TerrainBrushRingPass` + `Passes/TerrainBrushRing.slang`(SceneOverlay 段・床グリッドと同じ LDR 合成)。深度からワールド座標を復元し、ブラシ中心からの水平距離が外周 / 内周に近い画素へ線、内側へ減衰の薄い塗り、中心に点。**地表の画素だけ**(復元した高さ ≈ 地形の WorldData 高さ = 編集セッションが毎フレーム書き換えるノード高さ)= 木や岩の上に出ない・**ドラッグ中も盛った面に沿う**・読み戻しなし。深度が不連続な画素(輪郭・地平線)は距離の微分が巨大になるので捨てる(捨てないと輪郭に白い点が出た)。ランタイムは毎フレーム `TerrainEditSession::SetBrushPreview`(中心 XZ・半径・内周・色・地形の平行移動)を置くだけ(DebugDraw の線は廃止)。円の**中心**(カーソルの当たり位置)は CPU 高さへのレイで決める。ドラッグ中は触ったセクタの合成高さを**非同期で読み戻し**(`TerrainEditSession::RequestComposedReadbackAsync` / `CollectComposedReadbacks`。CPU は待たない・1 セクタ同時 1 本 = GPU の遅延が頻度の上限・1〜数フレーム遅れ)、届いた分を CPU 高さ(当たりのレイマーチが読む物理高さの配列)へ書く = 盛っている最中も中心がカーソルの下の盛った面に乗る。Body は作り直さない(確定は従来どおりストローク終了の同期読み戻し)。ストローク確定・Undo の上書きの前に未完了分を `DiscardComposedReadbacks`(遅れて届いた古い高さで戻さない)、セッション終了は完了を待ってから解放。実機: 押したまま 30.23 → CPU 31.96 m(物理は 30.23 のまま)→ 離して物理も 31.96 m → Undo で 30.23 m。テスト: RendererTests `TerrainEditGpuTest.AsyncComposedReadbackMatchesSyncAndHonorsDiscard`(同期とビット一致・同時 1 本・捨てた要求は出ない・未完了のまま End)。
- 未: 段階 5(WorldData 属性)。生成物・マテリアル ID・並べ替えは (i) のライブ cook で保存なしに出る。

**(h) 検証**
- C#(`ZenEditor.Tests`): `ApplyStroke` がメッセージの layerId の層へ書く(選択ではない)/ 不明な id は捨てる / 開始後ロックでも適用 / 自動作成しない / initial は SessionBegan の層 / base 補正の値 = α·u·(後 − 前)。
- C++: ツール状態の層変更がドラッグ中・読み戻し待ちの間は保留され、終わってから張り直す。SectorDelta はセッションの layerId を載せる。`canWrite = 0` ではストロークを始めない。`TerrainEditGpuTest` に base 補正を追加(補正後の合成 == 2 層を cook で合成した結果、許容 = 1 LSB)。
- 実機: 2 枚の Paint 層 A/B で A を彫る → B へ切替 → B を彫る → A のストロークを Undo/Redo → `terrain.probe` で物理 == CPU 高さ → Save All → 再 cook → 再起動 → 表示・物理が同じ(二重適用なし)。

**(i) ライブ cook = 足し算で出せない変更を保存せずに出す(2026-09-26)**
- 編集セッションは「高さの加算」だけを GPU で持つ。**生成物(Splines/Patches)は下の合成結果から作られる**・マテリアル ID は層の順で上書き・地形そのものの設定(寸法・スケール・マテリアル表など)も cook でしか出ない。これらは全スタックの GPU 合成へ広げず、**エディタが今の中身を cook し直してランタイムの地形リソースを差し替える**(前例 = エフェクトのプレビュー)。
- 流れ(`ZenEditor.Terrain/TerrainLiveCook` + `TerrainEditContribution`): メモリ上の `TerrainAsset` を `AssetSerializer.Write`(保存と同じバイト列。UI スレッド)→ `Intermediate/TerrainLive/<guid>/live{N}.source.znasset` → `Zen-TerrainCooker.exe` で `live{N}.cooked.znasset`(バックグラウンド)→ `SendSceneRegisterAssetPathAsync` → ランタイムはリソースを読み直し、GPU 実体が差し替わったので編集セッションを張り直す。通常の cook 済みキャッシュには書かない(保存済みの結果と混ざらない)。古い `live*` は消す。400 ms の待ちで連続した編集を 1 回にまとめ、同時に 1 つ(cook 中に進んだら終わってからもう 1 回)。1025² の地形で約 1.0 s。
- **起こす条件**: (1) `ComputeCookOnlySignature` = 「足し算で出せない部分」の指紋(`TerrainAsset` の全プロパティ。bulk は同一性・`EditLayers` は順序 + 種類 + 生成物の可視/α/u + `WeightAlpha`・それ以外は JSON。**`EditLayerHeightDeltas` は除く** = 手描きは加算で出る)が `RefreshTarget` で変わった(並べ替え・生成物の表示/不透明度・パッチ/スプラインの編集・マテリアル・地形の設定)。(2) **表示中の生成物より下**(`HasVisibleGeneratedLayerAbove`)の Paint 層へのストローク / その Undo/Redo / 可視・不透明度の変更 = 加算で即時に出したうえで、生成物を乗せ直すために cook する(ストローク直後は盛った高さ → 約 1 s 後に生成物が上書きした高さ)。
- **係数の整合**: 差し替え後のランタイムの物理高さは cook したときの係数(各層の α·u、非表示・生成物は 0)で入っている。cook を投げた時点の係数を控え(`_liveSnapshotScales`)、差し替え後の最初のセッション開始で `_appliedScale` をそれに揃える(以後の base 補正は差だけ送る)。保存したときも同じ(通常の cook-on-resolve が保存済みの結果を読み直す = 中身は同じ = 予約中のライブ cook は取り消す)。
- **再接続**: ランタイムを上げ直すと保存済みの cook を読む。未保存の変更があれば(dirty)最初のセッション開始でライブ cook し直す。
- **物理の読み直し**: `WorldPhysicsAttachment` は地形の Body を結線時の `ResTerrain` の物理高さから作るので、リソースが読み直されても当たりが古いまま残っていた(表示 45.0 m・物理 33.42 m)。結線した地形リソース(同一性 + `Generation`)を覚え、`PollBindings` の `ValidateTerrainResources` で変わっていたら結線し直す(新しい方が揃うまでは古い Body で当たる)。保存 → 再 cook の読み直しにも効く(以前からの潜在不具合)。
- **層の bulk 配列は短いことがある**(遅延確保。アセットの詳細パネルで足した層は `EditLayers` だけ伸びる)。ストローク / Undo / 並べ替えの前に `TerrainAsset.EnsureEditLayerBulkSlots` で埋める(以前は差分の枠が無い層へのストロークが**黙って捨てられ**、並べ替えは bulk を入れ替えずに層と添字がずれた)。
- テスト: PhysicsTests `TerrainReloadBindingTest.ReloadedTerrainRebindsCollisionToNewHeights`(平らな 10 m → RegisterAssetPath + Reload で 20 m の新世代 → コンポーネントが旧世代の間は 10 m のまま・新世代へ差し替えると 20 m。`ValidateTerrainResources` を外すと落ちる)。C# `TerrainBrushTargetTests`(指紋 = 手描きでは変わらず並べ替え・生成物・地形の設定で変わる・予約の条件 = Paint のみの可視は起こさず並べ替え / 生成物の可視 / 生成物より下のストロークで起こす・枠の無い層へのストロークが埋めて書く)。
- **実機確認(2026-09-26)**(T_Saddle に Patches[0] = 中心 (128, 127.6)・半径 15・高さ 45 と生成物レイヤー Roads を詳細パネルで追加・未保存): 追加直後 CPU / 物理とも 33.42 → 45.00 m / パネルで Roads を非表示 → 33.42 m・再表示 → 45.00 m / Paint 層を ↓ で Roads の下へ(ライブ cook)→ 盛る:直後 45.72 m → 約 1 s 後 45.00 m(生成物が上書き)/ ↑ で Roads の上へ → 45.72 m / Undo × 2 → 45.00 m / Redo × 2 → Save All → ランタイム再起動 → 45.72 m(保存済みの cook と一致)/ Roads を非表示(未保存)→ 34.13 m → ランタイム再起動 → 34.13 m(再接続でライブ cook)/ エディタ終了で未保存の変更はディスクに残らない。

---

## 9. 実装順とゲート

依存: L0 → L1 → L2 → **L2.5(最小一貫動作)** → L3 → L4 → L5 → L6 → L7。各段は単独でエディタ実機確認できる粒度。

| 段 | 内容 | ゲート | 主な実体 |
|---|---|---|---|
| **L0 WorldData 最小**(Height/Slope/Curvature + 共通サンプラ) | 3 層を cook 純関数で生成、整数 product 格納、GPU 常駐、`WorldDataSampler`(GPU)+ CPU 整数読み。差分更新(§4.3 局所規則)。植生 binder の R32F 焼き置換。Flow/Occlusion は**入れない** | 平面・放物面・鞍の解析値一致。セクタ境界一致。**差分更新 == 全体更新(バイト一致)**。`FoliageGpuScatterTest` 不変 | **実装済 2026-09-15**: `TerrainCook/WorldDataBuild.h/.cpp`(全体計算/差分更新/ノード化)・`TerrainNodeRecord.slopeChunk/curvatureChunk`(Field 9/10 = wire 更新・全地形は再 cook)・`ResTerrain::ReadNodeWorldData`・`Engine/Terrain/TerrainWorldData.h`(CPU)・`ZnShaders/Terrain/WorldData.slang`(GPU。`TerrainWorldDataParams` 48B + 行テーブル 16B。ノード index は採番規約から算術)・`TerrainRenderResource::WorldData()`・`FoliageScatterGen.slang` の接地を WorldData 直読みに置換(binder の R32F 焼き/`FoliageScatterDesc.heights` 廃止)。テスト: `TerrainCookTests` `TerrainWorldData.*`(解析値/穴/セクタ境界/差分==全体/解析ハイトマップ)・`RendererTests` `TerrainWorldDataGpuTest.*`(GPU サンプラ == CPU 参照・3×2 セクタ・全 LOD/スロット・範囲外・層欠損)。常駐は per-node テクスチャ(既存パターン)で、Texture2DArray 化は疎化(段階 B)と一緒に。 |
| **L1 編集レイヤー + ブラシ** | EditLayers(Paint 層)・`ComposeEditLayers`(cook + GPU)・ブラシ IPC・Undo・保存 | 基準画像不変(層なし)。ストローク後に描画/物理/WorldData が同じ高さ。GPU 合成 == cook バイト一致 | **L1-a 実装済 2026-09-15**: `TerrainAsset.EditLayers` + 並列 bulk(`AddPaintLayer`/`RemoveEditLayer`)・`EditLayerCompose.h/.cpp`(TerrainCookTests `TerrainEditLayer.*` 4 本)・cooker の名前解決+合成(C# `Cook_WithEditLayerAndMaterialIds_*`)・`AssetFileHeader::bulkNames`。**L1-b 実装済 2026-09-15**: `ZnRenderer/TerrainEditSession.h`(LOD0 セクタごと base R32F / delta R16_SINT / composed R32F。`Begin(terrain, lod0Heights, alpha, unit)` → `UploadDelta`/`MarkSectorDirty` → `AddPasses` = 合成 `Passes/TerrainEditCompose.slang` → WorldData 再計算 `Passes/TerrainWorldDataGen.slang`(dirty ∪ 4 隣接 = ハロ 1)→ 祖先を段ごとに `Passes/TerrainEditDownsample.slang`(cook の欠け象限フォールバックと同規則)→ `TerrainFeature::MarkNodeDirty`。`ReadbackComposed`/`ReadbackDelta` で保存・物理更新用に読み戻し)。ノードテクスチャは UAV|CopySource(`TextureRenderResource::Create` の extraUsage)。**バイト一致の仕掛け**: 傾斜の量子化を atan ではなく勾配²のしきい値表(`TerrainSlopeGradientSqThresholds`、cook と GPU が同じ表・同じ float 比較)に、高さ/曲率の丸めを「+0.5 して切り捨て」(HLSL round は偶数丸め)に統一、`precise` で FMA 縮約禁止。RendererTests `TerrainEditGpuTest`(3×2 セクタ・LOD3・ランダム差分・全ノードの高さ/Slope/Curvature がバイト一致・読み戻し一致・dirty 伝播)。**L1-c 実装済 2026-09-15(実機目視未)**: ブラシ CS `Passes/TerrainBrushApply.slang`(CPU 正本 `TerrainCook/BrushApply.h`。重みは距離²で定義 = sqrt 不使用。Raise/Lower/Flatten、32 スタンプ/dispatch)+ `TerrainEditSession::ApplyStroke`(影響セクタ = スタンプ円 AABB)。ランタイム `TerrainBrushSubsystem`(EditorRuntime。`IViewportClient::SetToolCapture/GetToolPointer` で素の LMB ドラッグを捕捉 → カーソルレイ → 物理高さのレイマーチ交点 → 半径/4 間隔のスタンプ → セッション。release で触ったセクタの delta を `TerrainEditSectorDeltaMsg` でエディタへ、composed を `ResTerrain::MutablePhysicsHeights` + `WorldPhysicsAttachment::RebuildTerrainSector` で物理へ)。IPC = `TerrainBrushToolMsg`(宣言的全量)/ `TerrainEditUploadDeltaMsg`(Undo/Redo・initial=1 は既存差分 = base を戻して二重適用防止)/ `TerrainEditSessionBeganMsg`。エディタ = ビューポートツールバーのブラシトグル + Raise/Lower/Flatten + R/S/H/T(`ViewportService.TerrainBrush` が真実、再接続で再送)、`TerrainEditContribution` がセクタ差分を `TerrainAsset.EditLayerHeightDeltas[layer]` の矩形へ書き戻し `IUndoRedo` へ前後スナップショット(Undo/Redo はランタイムへセクタ丸ごと再送)。テスト: RendererTests `TerrainEditGpuTest.BrushStrokeMatchesCpuReference…`(GPU delta == CPU 参照。丸め境界の 1 LSB だけ許容 = ブラシは GPU が正本で、保存される delta から cook が合成し直す)。**実機目視済 2026-09-15**(`PL_TerrainBaseline` / `T_Saddle`。エディタ自動化 = `zen editor start --allow-eval` + eval + マウス注入): ストロークで地形が盛り上がり、`terrain.probe`(新設コンソール: 物理レイキャスト高さと CPU 高さ場を同点で出力。引数省略 = 直前スタンプ位置)で物理 == CPU 高さ、Undo/Redo で描画・物理とも往復、Save All → 再 cook(`Intermediate/Cooked/<guid>.znasset`)→ 再起動後も盛り上がりが残り、ブラシ再有効化(initial delta)で二重適用なし。**直した罠**: (1) Undo の「前」スナップショットをセクタごとに取ると共有境界列が隣の「後」で汚れ縦線が残る → ストロークの全セクタが揃ってから前後を取り 1 段にまとめる(`TerrainEditContribution.RestoreGroup`)。(2) `TerrainEditSession::UploadDelta` が touched に入れず Undo/Redo 後の物理が古いまま → touched に入れる(initial は入れない)。(3) upload と同じフレームで読み戻すと古い delta を掴みエディタへ返して新しい Undo 段を積み Redo が消える → `_pendingReadbackFrames` で 1 フレーム遅らせる。**残(L1 仕上げ)**: 編集レイヤーパネル(層の追加/可視/alpha の UI。今は層 0 を自動生成)、マテリアル ID/WorldData ペイント、ブラシのカーソル表示 → 段階計画と契約は **§8.1/§8.2**(2026-09-25)。 |
| **L2 レイヤー定義 + 決定実装** | `PlacementLayer`(プリセット式のみ。グラフ UI は後)・CPU 決定実装(整数 lint 込み)・`PlacementGeometry.h` | CPU 決定実装 == C# 参照(整数厳密)。Debug/Profile・2 機種でバイト一致 | **実装済 2026-09-15**: `Engine/Sources/PlacementCook`(lib。決定経路 = 整数/Q16.16 固定小数のみ。`PlacementLintTest` がソースに float/double が無いことを固定)= `FixedPoint.h`(Mul/Div/Sqrt/Sin/Cos/Atan2/ToHalf = 整数多項式・整数 sqrt)・`PlacementHash.h`(splitmix64 系 `MakePlacementCandidateId(layerGuid, latticeVersion, originSector, cellIndex, attempt, parentId)`・値ノイズ)・`PlacementTypes.h`(`PlacementWorldDataLayer` 16 層 = 地形 `TerrainWorldDataSlot` と同値・`PlacementLayerDesc`/種/規則/予算/台帳/結果)・`PlacementGeometry.h`(固定小数双一次・法線・XZ 円 + Y 区間の交差・smallest-three 四元数)・`PlacementViability.h`(命令列 17 op のレジスタ機械 + プリセット `BuildPresetPlacementViability`)。GPU バックエンド = `ZnShaders/Placement/Viability.slang`(同じ int32/int64 演算 = **CPU とビット一致**。RendererTests `PlacementViabilityGpuTest` 5 本 maxDiff=0)。C# 参照 = `ZenEditor.Placement/Reference/*`(int/long のみ。既知値 4 個 + op 網羅がネイティブと一致)。レシピ = `PlacementRecipe.h`('PLRC'。C# `PlacementRecipeWriter` と同レイアウト)。テスト: `PlacementCookTests` 26 本(Debug/Profile 同一 golden hash `0xB471C0756EE5878D`)
| **L2.5 最小一貫動作** | 木 1 種・1 レイヤー・相 A/B・台帳(Delete/Move/Pin)・予算・16 B 出力・stream 投入。「焼く → 1 本移動・固定・削除 → 地形変更 → 差分再焼き」 | **差分再焼き == 全体再焼き(バイト一致)**。台帳が再焼き後も効く。Pin 拒否が動く | `PlacementBake`(tools)・`PlacementOverrides`・`PlacementIncrementalTest`。**台帳 CLI + 副作用書き戻し 実装済 2026-09-15**: `zen placement.override <level> --op delete\|move\|pin (--id <candidateId> \| --near x,y,z) [--to x,y,z] [--scale S] [--yaw deg] [--product <path>]` / `--list` / `--clear <id>\|all`(§6.5。`ZenEditor.CLI/Handlers/PlacementOverrideHandler.cs`・product 読み手 `ZenEditor.Placement/Recipe/PlacementProductReader.cs`)。`zen bake-placement` は焼いた後に副作用を地形へ書き戻す(`--no-write-terrain` で抑止): 焼きホストが `<out>.occupancy`(u8 1 m 格子)と `<out>.rootpatches`(u32 count + {x,z,radius,height,layerIndex}。`ZenBakePlacement` 末尾引数)を書き、ハンドラが `TerrainAsset.PlacementOccupancy` bulk と Kind=Patches 生成層 "Placement Root Patches" + `Patches[]`(Tag `placement:<layer>`・Additive 円・HalfSize=radius・Falloff 0.5)を入れ替え、バイト一致なら書かず、変化があれば同一 AssetId で保存 → runtime 配置へ再 cook。**契約(§10)**: 書き戻した占有/パッチは**次の**焼きの WorldData 入力(2 周目は回さない。同入力なら 2 回目で安定)。テスト: `ZenEditor.Tests/Placement/PlacementProductReaderTests.cs`(合成 product 1 セクタ 2 個体・raw 往復・占有寸法・yaw パック)。残 = Pin 拒否(予算超過)の検証・エディタ UI からの台帳操作 |
| **L3 実行時生成** | タイルキャッシュ・Density/Generate/Place の一般化・論理 mip 固定と保留・`FoliageScatterComponent` 互換 | 同条件 2 回で一致・カメラ往復で入れ替わらない(未常駐時も)。1 km² 草+落葉で < 0.5 ms | **実装済 2026-09-15(実機目視済)**: `BiomeAsset` を `BiomeCooker`(C# in-proc)が 'PLRC' product に cook → `ResBiome`(`BIOM`。Runtime tier の層だけ使う)→ `BiomeComponent`(生成半径/上限/seed/フェード/インポスタ)→ `BiomeRuntimeRenderBinder` が 1 レイヤー × 1 種 = `FoliageFeature` の 1 範囲(sourceMode 3)。`FoliageScatterGen.slang` `RuntimeTierCell`: footprint 格子(セル = 128/2^k m、density は採用確率にだけ効く)× viability 命令列(`ZnShaders.Placement.Viability`。WorldData は地形の GPU 行テーブル直読み)× 種 hash 区間 × BiomeId 層 × Occupancy 層(焼き個体の場所は置かない)× 傾斜制限 × 法線整列(nlerp)。CPU に個体なし。**タイルキャッシュは持たない**(毎フレーム決定的再生成 = 既存散布と同じ契約。WorldData は全ノード常駐なので §4.4 の保留規則は不要 = 後段のストリーミングと一緒に足す)。`FoliageScatterComponent` は同じ経路(sourceMode 0)のまま = 互換。テスト: RendererTests `FoliageGpuScatterTest.ViabilityModeAcceptsByProgramAndSpeciesInterval`(採用率 ∝ viability・種区間が互いに素な分割)。**実機**(Sandbox `PL_TerrainBaseline`): `B_Trees` に Runtime tier 層(sponza_71・footprint 4 m・density 300・傾斜 40°・法線整列 0.8)を追加 → 保存 → 地形 entity に `BiomeComponent`(半径 120 m)を付けると、`BiomeCooker` が cook-on-resolve で PLRC を作り、GPU 生成の個体が地形に沿って傾いて並ぶ(CPU 個体なし)
| **L4 焼き込み拡張** | 複数レイヤー・競合・子生成・親子整合つき予算・essential・品質 tier・衝突体登録・CLI | 2 回焼いてバイト一致。差分 == 全体。PIE で岩に乗れる(全品質設定で同じ) | **実装済 2026-09-15**: `PlacementBake.h/.cpp` = セクタ単位・チェッカーボード 2 相(相 A = はみ出し ≤ maxProtrusion、相 B = 8 近傍 A の最終集合を固定コライダ)・台帳の事前登録(Delete/Move は除外集合、Move/Pin は固定個体 = 予算に計上・落とさない)・候補 = footprint 格子 × 密度 × viability(順位 = priority↓ viability↓ id↑)・attempts 再試行・排他グループ(0 = 全体)・子生成(親側の children/childCount/childOffsetMax、子側 density = 親 1 個あたり期待本数、深さ ≤ 3)・予算(根個体を viability 昇順に部分木ごと落とす)・品質 tier/essential フラグ・`kPlacedFlagCollision`。差分再焼き = `HashPlacementSectorInput`(seed・レイヤー・台帳・セクタ ±1 テクセルの全 WorldData)→ dirty ∪ B 近傍 → `BakePlacementSectors`(前回結果は product の**厳密チャンク** `PlacedInstanceExactProduct` から復元)= **全体とバイト一致**(`PlacementIncrementalTest` ランダム編集列)。product = `PlacementProduct.h`('PLCD': 16B 個体 + ID 表 + 厳密表、セクタ = チャンク、型テーブル = meshGuid + essential/collision フラグ、Hard import にメッシュ)。焼きホスト = `Tools/PlacementBakeHost`(C ABI `ZenBakePlacement`: レシピ + cooked 地形 + 台帳 + 前回 product → product + 占有マスク)。CLI = `zen bake-placement <level> --biome … [--terrain …] [--out …] [--full] [--seed N]`。ランタイム = `ResPlacedInstances` + `PlacedInstancesComponent`(品質 tier で essential 以外を間引く)→ `PlacedInstancesRenderBinder` が型ごとに `FoliageFeature` の 16B レコードモード(sourceMode 2。位置量子化/smallest-three/f16 を CS が復元 = CPU に行列なし)、衝突 = `WorldPhysicsAttachment::TryBindPlacedInstances`(collision=Static の型を共有形状の Static Body に。**実機**: 959 個体 → 959 Body)。**実機目視済**(Sandbox `PL_TerrainBaseline` + `B_Trees`(sponza_276)= 斜面を避けて散布、差分再焼き 0 セクタ)。残: 子個体の相 B 越境、PIE で岩に乗る目視、複数品質設定の実機比較
| **L5 バイオーム + グラフ UI** | BiomeAsset・領域焼き・グラフ→2 バックエンド・ヒートマップ・バジェット地図 | GPU == CPU 許容差内。真上地図表示 | **実装済 2026-09-15(実機検証済)**: **エディタ** = `ZenEditor.PlacementEditor`: バイオームエディタ(BiomeAsset のレイヤー表・複製/並べ替え・子レイヤー・詳細パネル・Undo)と配置グラフエディタ(Nodify のノードグラフ・編集ごとに `PlacementGraphCompiler` で再コンパイルし、失敗ノードを赤表示・命令数/レジスタ/ハッシュを表示)。New Asset → Biome / Placement Graph。**2 バックエンド** = グラフ/プリセット → 命令列 1 本 → CPU 決定実装(PlacementCook)と GPU(`ZnShaders/Placement/Viability.slang`。L2 でビット一致を固定)。**真上地図(World Partition)** = 配置ツールバー(`IPlacementMapSource`、実装 = `PlacementMapSource`): (a) **Heat Map** = 選んだバイオームのレイヤーの viability を地形全体で評価(4 m/テクセル)して半透明で重ねる。評価は焼きホストの CPU 決定実装(GPU 版とビット一致なのでエディタは IPC なしで同じ値)、バイオームは編集中の内容を使う。(b) **Budget** = 焼き product のセクタごとの個体数で着色し、個体数・型数・固定個体数をラベル表示、レイヤーの `Budget.MaxPerSector` 超過を赤枠(焼きは予算で根個体を落とすので、超過は台帳の固定個体や essential が上回った時だけ)。native `ZenWritePlacementSectorStats`(PLST raw)→ `PlacementSectorStats` → `<product>.budget.json`。超過は焼き時に警告する(product を書く時点 = 保存時警告)。(c) **Bake / Bake Selection** = `PlacementBakeRunner`(CLI `bake-placement` と共用。保存済みアセットを読む)。**領域焼き** = 選択セルを覆うセクタだけ: native `SelectPlacementBakeSectors`(領域内の dirty か Force なら領域内全部 + 依存する相 B 近傍。領域外の dirty は inputHash が古いまま残り次回拾われる)。CLI は `--region minX,minZ,maxX,maxZ`。テスト: `PlacementCookTests` `RegionBakeLeavesDirtySectorsOutsideRegion` / `ForcedRegionBakeRebakesUnchangedSectors`(領域外は前回のまま・その後の全体差分焼きは全体焼きとバイト一致)、C# `PlacementMapOverlayTests`(PLST 往復・予算超過・budget JSON・領域の解釈・セクタのヒットテストと色・地図状態)、既存 `PlacementReferenceTests`(グラフコンパイラ)。**実機**(Sandbox `PL_TerrainBaseline` + `B_Trees`): CLI `--region 0,0,1,1` = 6 セクタ(領域 4 + 相 B 依存 2)→ 続く全体差分焼き 14 セクタ・959 個体。エディタの World Partition でヒートマップ(128×128)・バジェット(959 個体 / 4×4 セクタ / 最大 64)・地図からの焼き(0 セクタ再解決)を確認。**残**: 三角形数(メッシュ asset に三角形数の要約が無い)・バイオームエディタからヒートマップを開く導線・グラフエディタの選択セクタ viability プレビュー・焼きの進捗のセクタ着色・エディタ内での GPU ヒートマップ(ランタイム IPC) | `ZenEditor.PlacementEditor`(エディタ・`PlacementMapSource`)・`ZenEditor.Placement`(`PlacementBakeRunner`・`PlacementSectorStats`・`PlacementBudgetMap`)・`ZenEditor.WorldPartition`(オーバーレイ)・PlacementCook `SelectPlacementBakeSectors` |
| **L6 有限範囲層 + Patches/Splines + 副作用** | Occlusion(scanRange)・Water/Road/Object 距離場(R 打ち切り厳密 EDT)・パッチ・スプライン・rootPatch | 局所 EDT == 全体 EDT。道路沿いに植生が退く。木の下に岩が出ない | **cook/product/ランタイム露出 実装済 2026-09-15(実機目視未)**。純関数 = `TerrainCook/TerrainPatch.h`(パッチ/スプラインを Paint 層と同じ int16 差分 + ID + 重みへ焼く)・`DistanceField.h`(R 打ち切り厳密 EDT・Log/Linear)・`OcclusionBuild.h`(方向スキャン)。**cooker**(`Tools/TerrainCooker/main.cpp`): payload `Patches[]`(Shape/CenterX/CenterZ/HalfSizeX/HalfSizeZ/RotationDeg/CornerRadius/Falloff/Blend/Priority/HeightValue/MaterialId/WeightScale。m 単位 → テクセル換算)・`Splines[]`({Kind(Generic/Road/Water), Points[{X,Z,HalfWidth,Height,Shoulder,EmbankmentDrop}], Closed, Blend, Priority, MaterialId})を読み、`EditLayers[i].Kind` = Splines/Patches の層はその位置までの合成結果をベースに `RasterizeTerrainPatchLayer` で**生成**(1 層ずつ in-place 合成 = 一括合成と同じ演算列)。Occlusion = 2 m(factor 4 箱平均・`OcclusionDirections`/`OcclusionScanRange`)、DistanceRoad = Road スプラインのマスク → EDT(R = `RoadDistanceRange`)、DistanceWater = (`SeaLevelEnabled` かつ h ≤ `SeaLevel`)∪ Water スプライン → EDT(R = `WaterDistanceRange`)、Occupancy/DistanceObject = bulk `PlacementOccupancy`(1 m 格子 u8。焼き込み配置が書く)を ×2 持ち上げ / 1 m で EDT(R = 32 m)。粗い層は `UpsampleNearest`(WorldDataBuild.h)で 0.5 m へ持ち上げてから Slope と同じ `BuildTerrainWorldDataNodeLayer` でスライス/2:1 間引き。**product**: `TerrainNodeRecord` Field 11..22 = flow/occlusion/distanceWater/distanceRoad/distanceObject/occupancy/paint0..3/biomeId/biomeWeight chunk(全て 257² u8、kTerrainInvalidChunk = 層なし。wire 更新 = 全地形は再 cook)。写像は `TerrainNodeWorldDataChunk`/`SetTerrainNodeWorldDataChunk`(`TerrainWorldDataLayer` enum 14 層)。**ランタイム**: `ResTerrain::ReadNodeWorldData(layer)`/`HasWorldDataLayer`・CPU `TerrainWorldDataSlot`(16 スロット = `PlacementWorldDataLayer` と同値)・GPU 行テーブル `TerrainWorldDataRowGpu` 64B(16 SRV。`WorldData.slang` kTerrainWorldDataSlot* 追加。無い層 = SRV 無効 → Sample* が false)・`TerrainRenderResource` が全層を R8 per-node テクスチャで常駐(`TerrainNodeDesc::worldDataExtra[12]`)。**編集セッションは Slope/Curvature だけ再計算**し、有限範囲/大域層は触らない(再 cook が正本 = §4.3 の差分更新は cook 純関数 `Update*` で用意済みだが GPU/セッションへは未接続)。C#: `TerrainAsset.Patches/Splines/SeaLevel(+Enabled)/OcclusionDirections/OcclusionScanRange/RoadDistanceRange/WaterDistanceRange/WorldDataPaint[4]/BiomeIds/BiomeWeights/PlacementOccupancy`・`AddGeneratedLayer(kind, name)`・`AddProceduralLayer`。テスト: `TerrainCookTests`(DistanceField/OcclusionFlow/TerrainPatch)・C# `Cook_WithRoadSplineAndPatch_*`(道路下が平ら・DistanceRoad 0→単調→255・パッチ ID)。**残**: パッチ/スプラインのエディタ UI(今はアセットのリスト直編集)・セッション内の有限範囲層差分更新・Texture2DArray 化(rootPatch/`PlacementOccupancy` の書き戻しは L2.5 行 = `bake-placement` 実装済 2026-09-15) | `TerrainPatch.h`・`DistanceField.h`・`OcclusionBuild.h` |
| **L7 大域層 + 侵食 + 変位バッファ + 穴** | Flow(4 m 全体再計算 + 閾値 dirty)・Procedural 層・表面変位バッファの口・穴 | 侵食後に Flow に沿って植生が並ぶ(目視)。基準画像更新 | **実装済 2026-09-15(侵食は実機検証済)**: **cook 層** = Flow(`FlowBuild.h`。D8 累積 → log。4 m = factor 8 の `DownsampleHeightField` → `BuildTerrainFlow` → `UpsampleNearest`。`FlowChangedSectors` で閾値 dirty を出す口あり・配置側の接続は未)・Procedural 層(`EditLayers[i].Kind = Procedural` の bulk `EditLayerHeightDeltas[i]` を Paint と同じ保存差分として合成。`AddProceduralLayer` は Locked)・Paint0..3 = bulk `WorldDataPaint[000..003]`・Biome = `BiomeIds`/`BiomeWeights`(product/ランタイム露出は L6 と同じ Field 11/17..22)。**侵食 GPU ベイク** = `Renderer/TerrainErosionBake` + `Passes/TerrainErosion.slang`: LOD0 全体場(R32F)に液滴 → 熱侵食 → 差分化(R16_SINT)を数フレームで回す。液滴は**排他箱**のバッチ(箱 = 一辺 2·reach + jitter、reach = maxLifetime + ブラシ半径 + 2。1 スレッド = 1 箱、箱内の液滴は中央から出発して箱の外へ書かない = 場へ in-place・液滴 1 個の式は CPU 参照 `Erosion.h` と同じ。格子オフセットはバッチごとにハッシュ)。並列の加算カウンタは使わない(テクスチャ要素へのアトミック加算に頼った初版は質量が壊れた)。熱侵食 = gather のダブルバッファ(CPU と同式)。**駆動** = エディタの Terrain パネル「侵食ベイク」(旧: ビューポートツールバー「Erode」)→ `TerrainErosionBakeMsg` → `TerrainBrushSubsystem` がベイクを開始し、`TerrainErosionStatusMsg` で進捗、完了後に全セクタの差分を strokeId 最上位ビット付き `TerrainEditSectorDeltaMsg` で返す → エディタ `TerrainEditContribution` が Procedural 層 "Erosion"(無ければ作る)へ**加算**し Undo 1 段("Terrain Erosion")。ランタイムは物理高さ + Jolt Body を侵食後で更新し、編集セッションを張り直して表示を更新。侵食層の Undo/Redo は base 補正(§8.2 (e)・2026-09-26)で表示にも反映する(旧: アセットだけ・保存 → 再 cook で表示)。**穴** = MaterialID 255(`kTerrainHoleMaterialId`): 物理高さ = FLT_MAX(cooker の physics chunk。Jolt HeightField の非衝突サンプル)、頂点生成は穴の頂点をパッチ内で主対角線上の穴の連なりの先頭へ畳む(3 頂点とも穴の三角形は面積 0)。**表面変位バッファの口** = `TerrainFeature::SetSurfaceDisplacement(heightSrv, flagsSrv, texels, centerX, centerZ, extent)` / `ClearSurfaceDisplacement`(窓内の頂点高さへバイリニアで足す。変更で cut 中の全ノードを再生成。CVar `r.Terrain.Displacement`)。書き手(雪・轍)は未。テスト: RendererTests `TerrainErosionGpuTest`(液滴: 質量 Σh 相対誤差 < 1e-4・CPU 参照との 16×16 ブロック相関 0.887・差分化 = `ErosionToLayerDelta` 一致 / 熱侵食: CPU との最大差 2e-6 m・穴不動)・`TerrainErosionPlanTest`(箱の排他と出発領域)・`TerrainFeatureGpuTest.HoleVerticesCollapseAlongDiagonal`・`SurfaceDisplacementAddsHeightAndClears`(+1.5 m / 解除とも誤差 0.00 mm)・C# `TerrainCookToolTests.Cook_WithHoleMaterialId_WritesNoCollisionPhysicsSamples`。**実機**(Sandbox `PL_TerrainBaseline`・1025² 場・液滴 200k + 熱 8): 進捗 8%→94%→完了、16 セクタ送信・物理 16 セクタ再構築、`terrain.probe (128,128)` 33.60 → 33.26 m(物理 == CPU 高さ)、エディタに Procedural 層 Erosion(非ゼロ 1,014,716 テクセル)、保存 → 再 cook → 再オープンで形状と物理高さが保たれる。観察: 斜面に液滴の堆積による細かな段々模様が出る(パラメータ既定値の見た目。調整 UI は未)。**残**: 侵食パラメータの UI(今は既定値の固定ボタン)・Wear/Deposition のペイント層出力・侵食後の Flow 目視と配置の再焼き連動・WorldData ペイントのブラシ IPC・表面変位の書き手 | `FlowBuild.h`・`Erosion.h`・`TerrainErosionBake`・`TerrainErosion.slang`・`TerrainVertexGen.slang`(穴・変位)・`TerrainBrushSubsystem`(侵食駆動)・`TerrainEditContribution`(Erosion 層) |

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

---

## 13. 地形フィーチャー: 道・川・木(2026-09-27 起草・13.1〜13.3・13.5・13.7〜13.10 実装済・実機確認済。13.6 は実機未)

### 13.0 参照(概念のみ)と対応表
- **Decima(HFW / Death Stranding)**: 高さレイヤースタック(Base / Macro / Bake / Snow / River / Road / Refinement / Scratch)。Road Layer / River Layer は**スプライン駆動の生成層**。ペイントデータ層 = Placement_* / Ecotope / Variance_* / Topo_Roads / Water_Flow・Water_Vorticity。ブラシ = Sculpt / Flatten / Smooth / PaintEraser、Pencil / Regular / Flow。
- **UE**: Landscape Splines(制御点 = 幅 / 側方・端フォールオフ、区間 = 層名 / Raise・Lower)、Water plugin(WaterBodyRiver = スプライン + 水面メッシュ + Water Brush の高さ/重み層 + 流速)、PCG(スプライン沿い・バイオーム)。
- **Cyllista(Cygames)**: Houdini による手続き地形 + バイオームマスク + スプライン道路(オフライン生成 → エンジンへ焼く)。
- 共通項: (1) **道/川はスプラインが真実で高さ層は生成物**、(2) 木はペイント/バイオーム条件からの手続き配置、(3) 生成物は非破壊層として手描きと分離。

| 概念 | Decima | UE | Zen |
|---|---|---|---|
| 道/川の形 | Road / River Layer | Landscape Splines / WaterBodyRiver | `TerrainSplineComponent`(Entity)+ `SplineComponent` → `TerrainAsset.Splines`(Tag 付き生成物)→ 種類別の Splines 層 "Road" / "River" / "Spline" |
| 道/川の副作用 | Topo_Roads / Water_Flow | 層の重み / 流速 | 高さ(Alpha / Min)+ MaterialID + WorldData DistanceRoad / DistanceWater(§9 L6 既存) |
| 木 | Placement_Trees(ペイント)+ Ecotope | PCG / Foliage | Biome recipe(viability に DistanceRoad / DistanceWater / Paint0..3)+ 焼き / 実行時(§9 L2〜L5 既存)。ペイントブラシ = §8.1 段階 5 |
| 水面 | 別系(Water_Flow を読む水シェーダ) | WaterBodyRiver のメッシュ | **未**(§13.4) |

### 13.1 `TerrainSplineComponent`(`ZnEngine/Components/TerrainSplineComponent.h`。実装済)
- `RequireComponent = SplineComponent`(→ Transform も)、`AddComponentMenu = "Landscape/Terrain Spline"`。同じ Entity に複数可(個体 = コンポーネント id)。
- 保存: `_kind`(`TerrainSplineKind` Generic / Road / River = C# `TerrainSplineKind` の Generic / Road / Water と同値)、`_halfWidth`(m 3)、`_shoulder`(m 2)、`_embankmentDrop`(m 0。Generic / Road)、`_depth`(m 1。River)、`_bankHeight`(m 0.5。River)、`_materialId`(255 = 変えない)、`_blend`(`TerrainSplineBlend` Auto / Alpha / Additive / Min / Max。Auto = Road / Generic は Alpha・River は Min)、`_priority`、`_affectHeight`(false = 塗るだけ = Additive 0)、`_sampleSpacing`(m 1)。
- ランタイムは純データ(描画・物理に関与しない)。形は SplineComponent(ローカル)+ Entity のワールド TRS。ビューポート編集は既存の SplineEditVisualizer(点・接線・追加・削除・ギズモ)がそのまま効く = **地形専用の IPC / visualizer は増やさない**。

### 13.2 エディタ同期(`ZenEditor.Terrain/TerrainSplineSync.cs` + `App/TerrainSplineSyncContribution`。実装済)
- 契約: `TerrainAsset.Splines` のうち `Tag = "spline:<entityId>/<componentId>"` の要素は**生成物**で、エディタがレベルの `TerrainSplineComponent` から作り直す。Tag が空(手で足したもの)は位置ごと残す(`TerrainPatch` の `placement:` と同じ形)。
- 入力 = レベル文書(`TerrainSplineDocumentReader`: 型名 `TerrainSplineComponent` / `SplineComponent` / transform を歩き、親子合成したワールド TRS を持つ)と、レベル内の各 `TerrainComponent`(`_terrain` → TerrainAsset・Entity のワールド平行移動)。スプラインは、帯の幅(halfWidth + shoulder)ぶん膨らませた XZ AABB が地形範囲 [0, (samples−1)·0.5 m]² と交わる地形に入る(複数地形にまたがれば両方)。
- 変換: `SplineCurveEval`(C++ `SplineCurve` の C# 移植。Auto = Catmull-Rom / Curve / CurveBreak / Linear / Constant・3 次 Hermite・弧長表 16 分割 + Newton)で `_sampleSpacing` m ごとの折れ線(制御点を必ず含む)にし、点の X/Z = ワールド − 地形 Entity 平行移動 − Origin(m。cooker が / 0.5 でテクセル化)、Height = ワールド Y − 同 − OriginY。mm に丸める(ギズモの微小な揺れで cook を繰り返さない)。
  - Road / Generic: Height = 曲線の Y、HalfWidth / Shoulder / EmbankmentDrop = コンポーネント値。
  - River: Height = 曲線の Y − depth(川底)、EmbankmentDrop = depth + bankHeight(法肩の外縁で川底 → 土手)、blend Auto = Min(掘るだけで盛らない)。Kind = Water(DistanceWater の種)。
- 層: 種類ごとに `Splines` 層 "Road" / "River" / "Spline" を(無ければ末尾 = 最後に適用へ)足し、`TerrainSpline.LayerId` に束縛する。**cooker**(`Tools/TerrainCooker/main.cpp`)は Splines 層を生成するとき `LayerId == 層の Id` のスプラインと `LayerId` 空(旧データ互換)のスプラインだけを描く = Decima の Road Layer / River Layer のように層ごとに表示 / 順序を扱える。
- 起動: `ISceneService.Edited`(構造 / コンポーネント値(詳細パネルの編集も含む。SceneEditModel.md)/ Undo / ランタイムからの visualizer 書き戻し)を 250 ms でまとめてレベル全体を読み直し(スプラインは少数)、結果が**変わった地形だけ** `MarkDirty` → `TerrainEditContribution.NotifyTerrainChanged`(未アタッチなら地形をアタッチしてライブ cook を予約 / 同じ地形なら指紋比較 / 別の地形を編集中なら保存 → 再 cook)。ブラシモードでなくても反映される。
- Undo: スプライン / コンポーネントの Undo は文書の変更として来る → 同じ経路で作り直す。アセット側に Undo は積まない(派生物)。保存で確定。
- 制限: 地形アセットを複数レベルで共有すると、開いていないレベル由来の生成物は消える(v0。Tag にレベル id を含めるのが次)。

### 13.3 検証(実装済)
- **実機 2 回目(2026-09-27 夕・同レベル・zen CLI = MCP と同じ Operations 層)**:
  - 熱図(§13.7): `Terrain.PaintTool` → ドラッグ → `viewport.viewmode 38` + `viewport.terrainworlddata 10` = 塗った帯が赤〜緑の熱図で Lit に重なる。
    `viewport.terrainworlddata 7` で道の DistanceRoad(帯 = 距離 0 が暗、Log で外へ落ちる)を真上から確認。
  - 道(§13.8): `Terrain.AddRoadSpline` → 地形中央 (256, 256) に X 方向 ±24 m の 2 点。ライブ cook 1.9 s(edit layers 2 = 1 generated / 1 splines・
    worlddata mask 0x01cf → 0x01ef)。`terrain.probe`: z = 253..259 が 34.108 で平ら(半幅 3 m)、x = 230..280 は 48.2 → 40.4 → 34.1 → 31.0 → 30.2
    = 中心線が地形に沿う(FollowTerrain)。z = 250/262 は帯の外(33.8 / 35.6)。
  - 川(§13.8): `Terrain.AddRiverSpline` → Z 方向 ±24 m。道と重ねたままでは Min が道(平ら)より下へ掘れず変化なし(意図どおり)。
    Entity を (200, 200) へ移動(eval で `_translation` を書き換え)→ ライブ cook 3.1 s(3 層 / 2 splines / mask 0x01ff)→ 中心線沿い z = 190..210 が
    **全点ちょうど −1.000**(depth 1・地形に沿う)。横断 x = 198/200 = 37.96(川底)、202 以降は元の斜面(Min = 低い側を採る)。
  - 植生ブラシ(§13.9): eval で FoliagePaintedComponent の Entity(`_mesh` = アセット id 文字列)を作り `Terrain.FoliageTool` → ドラッグで
    **41 個**(`_instanceData` 205 float)→ Shift ドラッグで **28 個** → Undo 41 → Undo 0 → Redo 41。描画はメッシュの cook が通るもので確認
    (Sandbox の Bistro FBX 群は旧形式で cook 失敗 = 描けない。`siEoZ_LOD0_TIER2_000` に差し替えて個体が地表に並ぶのを目視)。
  - 筆圧(§13.6): タブレットが無いので未。
  - 直したもの: パネルの「道/川を追加」の中央計算が 0.25 を直書きしていた → `TerrainSplineSync.SampleSpacingMeters`(0.5)/2 に。
  - 見つけた別件: cook-on-resolve に失敗するメッシュ(旧形式 FBX)は同期のたびに再試行してログが溢れる(失敗の記憶が無い)。
- **実機(2026-09-27・Sandbox `PL_TerrainBaseline` = T_Saddle 1025²・4×4 セクタ)**: eval で Road(Y=33・半幅 4・法肩 3)と River(Y=40・depth 2・半幅 5)の Entity(Transform + Spline + TerrainSpline)を作る → 同期「地形スプライン 2 本を写しました」→ ライブ cook(edit layers 3 = 2 generated / 2 splines・15.5 s。1025² は cook が重い)→ GPU 実体と Jolt を再結線 → `terrain.probe`: 道の中心 (64,140) 40.25 → **33.00**、川の中心 (148,170) → **38.00**(= 40 − 2)、帯の外 (64,128)/(192,128)/(128,192) は不変。スクリーンショットで平らな道と川底の溝を目視。
- **実機(WorldData ペイント)**: `Terrain.PaintTool` → マウスドラッグ → ランタイム「WorldData ペイントのストローク 1 終了(target=1)」→ エディタ「WorldData ペイント "Density": 2 セクタを塗りました」→ Undo/Redo True・警告なし → 次のライブ cook の worlddata mask が 0x00ff → 0x01ff(paint0 が product に載った)。
- C# `SplineCurveEvalTests`(2 点 Auto = 等速直線・Catmull-Rom・Linear / Constant・閉曲線・折れ線化)/ `TerrainSplineSyncTests`(座標変換・River の換算と Min・生成物の差し替えと手置き保持・無変更 false・範囲外除外と既存層再利用・塗るだけ・文書読み)/ `TerrainCookToolTests.Cook_WithLayerBoundSplines_DrawsEachSplineOnlyOnItsLayer`(層 A の道だけ平ら・非表示層 B の道は描かれない・束縛なしは全層)。

### 13.5 WorldData ペイントブラシ(§8.1 段階 5 の v0。2026-09-27 実装・実機確認済)= Decima の Placement_* / Ecotope ペイント
- **正本はエディタの bulk**(`TerrainAsset.WorldDataPaint[k]` u8・ソースと同寸)。GPU は表示。cook はそのまま product の paint0..3 に積む。
- 経路: Terrain パネル「塗る」(属性 = Paint0..3。名前は `TerrainAsset.WorldDataPaintNames`、既定 Density / Wear / Variation / Custom)→ `TerrainBrushToolMsg.target`(0 = 高さ / 1..4 = Paint0..3)→ ランタイム(`TerrainBrushSubsystem`)は彫らず、押した時点のブラシ値と毎フレームのスタンプ(ワールド XZ + 筆圧)を `TerrainBrushStampsMsg`(phase 0)で返し、離したら phase 1 → エディタ `TerrainPaintContribution` が **CPU で塗る**(`ZenEditor.Terrain/TerrainPaintBrush.cs`: 重みは高さブラシ `BrushApply.h` と同じ w(d²)、v' = clamp(v ± strength·255·w·pressure)、Shift = 引く)→ 触ったセクタの LOD0 + 祖先ノード(2:1 最近傍間引き = cook と同じ)を `TerrainWorldDataUploadMsg` で GPU 常駐テクスチャへ上書き(`TerrainRenderResource::UploadWorldDataLayer`: 層が無ければ作って行テーブルを書き換える)= 実行時生成(BiomeComponent の viability に Paint を入れた層)がその場で追従する。
- ストローク終了: bulk 差し替え・dirty・Undo 1 段(触ったセクタ矩形の前後・Undo/Redo は矩形を戻して同じ経路で GPU へ写す)・`TerrainToolState.NotifyTerrainAssetChanged` → ライブ cook(WorldDataPaint は指紋に入っている)= 再接続後や焼き(bake-placement は cooked を読む)とも整合する。
- ランタイムは GPU 読み戻しも物理更新もしない(CPU が正本なので決定性の問題が無い)。書ける条件 = ハイトマップがある(層ロック等の概念は無い)。
- **残**: 値のヒートマップ表示(ビューモード。今は生成結果 = 草木の出方で見る)、属性の型(ID / ベクトル)と値域の定義、ブラシ形状の追加(Pencil / Flow)、`WorldDataPaintNames` の詳細パネル編集(今はアセットの詳細で直編集)。
- テスト: C# `TerrainPaintBrushTests`(重み・足す/引く/飽和・境界共有セクタ・LOD0 スライス / LOD1 間引き / 場外 0・祖先列挙)。

### 13.6 ペンタブレットの筆圧(2026-09-27 実装・実機未 = タブレット無し)
- Windows 窓(`WindowsApplication` WndProc)が `WM_POINTERDOWN/UPDATE/UP/LEAVE` で `GetPointerType` = PT_PEN のとき `GetPointerPenInfo` の
  `pressure / 1024` を `WindowsWindow::SetPenState` に保存し、既定処理へ流す(マウスメッセージの合成はそのまま = 入力経路を変えない)。
  `PlatformBaseWindow::GetPenPressure()`(ペン以外 = 1)/ `IsPenActive()`。
- `IViewportClient::GetToolPressure()`(既定 1)→ `EditorViewportClient` が `OnMouseMove` で窓の値を写す → `TerrainBrushSubsystem` が
  `TerrainBrushToolMsg.penPressure`(Field 15。パネル「筆圧で強さ」既定 ON)のときスタンプの `pressure` に載せる。高さブラシ(GPU/CPU
  `k = w × pressure`)と WorldData ペイント(`TerrainPaintBrush`)は元から筆圧を掛ける式なので下流は不変。
- 未: 傾き・筆圧で半径・筆圧カーブ。ペンの hover(非接触)は pressure 0 = スタンプしても効かない(押してから描く)。

### 13.7 塗った値の可視化 = WorldData 熱図ビュー(2026-09-27 実装・実機確認済)= Decima「Debug Paint」/ UE レイヤー可視化
- 表示モード `ViewMode::TerrainWorldData`(38。メニュー Terrain › WorldData Heatmap)= `DebugViewMode::TerrainWorldData`(33)。
  `DebugView.slang` が深度 → ワールド XZ → `SampleTerrainWorldDataUnorm`(地表合成・配置と同じサンプラ・LOD0)で層の値を取り、
  Lit(露出後)に熱図(暗青 0 → 青 → 緑 → 黄 → 赤 1。値が小さいほど地形が透ける)を重ねる。地形の外・層なし・地形なしは Lit のまま。
- 層の選択 = CVar `viewport.terrainworlddata`(0..15 = TerrainWorldDataSlot。既定 10 = Paint0)。Terrain パネル「塗りを表示」が
  表示モード 38 と CVar(10 + 属性)をまとめて切り替え、属性を変えると追従、オフで Lit(0)に戻す。
- 地形の参照は `TerrainFeature::FirstWorldData()`(最初の地形。配置の平行移動込み)。CB は `TerrainWorldDataParams` を平坦に運ぶ(48B + slot)。
- テスト: `RenderPipelineBranchTest` に 38 のフレーム(地形なしで宣言違反 0)。未: 実機目視・凡例(値スケール)の表示・複数地形。

### 13.8 点ごとの幅・地形に沿う・パネルから追加(2026-09-27 実装・実機確認済)
- **点ごとの幅** `TerrainSplineComponent._pointWidthScale`(TArray<float>。index = SplineComponent の点、無い点は 1)。同期が入力キーで線形補間し
  `HalfWidth × 倍率` を折れ線の各点に書く(UE の制御点幅・Decima の川ノード幅と同形)。詳細パネルの配列で編集。
- **地形に沿う** `_followTerrain`(既定 true)→ `TerrainSpline.FollowTerrain`。点の Height はオフセット(道 0 / 川 −depth)で、cooker が
  Splines 層を生成するときに**その位置までの合成高さ**(バイリニア。穴は近傍)を足す = 道は中心線の高さで横に均すだけ、川はその高さから掘る。
  false = 曲線の Y が目標高さ(切土・盛土)。パネルから作った直後に地形を壊さないための既定。
- **パネル「道を追加 / 川を追加」**(`Terrain.AddRoadSpline` / `Terrain.AddRiverSpline`。`TerrainSplineSyncContribution`): 最初の地形の中央に
  Transform + Spline + TerrainSpline の Entity(道は X 方向、川は Z 方向に ±24 m の 2 点)を置いて選択する。以後はビューポートのハンドル
  (Ctrl+クリックで点追加)と詳細パネルで整える。同期は文書の変更で自動。
- テスト: `TerrainSplineSyncTests.Apply_FollowTerrain_WritesHeightOffsetAndPerPointWidth`・`DocumentReader…`(配列読み)・
  `TerrainCookToolTests.Cook_WithFollowTerrainSpline_CarvesRelativeToLocalHeight`(斜面に沿う川 = 中心線が 斜面 − 2・帯の外は不変)。
- 未: クリック位置に置く(runtime のヒットをエディタへ返す経路)・ハンドルでの幅編集(今は数値)。

### 13.9 植生インスタンスブラシ(置く / 消す。2026-09-27 実装・実機確認済)= UE Foliage Mode・Decima の手動配置
- 対象 = 選択中の Entity の `FoliagePaintedComponent`(無ければレベル内の最初)。`_instanceData` = {x, y, z, yaw, scale} × N(ワールド)。
- ブラシ target = 5(Terrain パネル「植生」)。**置く** = ランタイム(`TerrainBrushSubsystem::SendFoliageBrush`)が各スタンプの円内に決定的な
  乱数(ストローク id・スタンプ番号・個体番号のハッシュ)で個体を生成(一様 r = R√u、縁は重み w(d²) で確率を落とす、密度 = 強さ 個/100 m²、
  上限 64 個/スタンプ)、高さは地形の CPU 高さ(物理と同じ場)、yaw 一様・scale 0.8..1.2 → `FoliageBrushMsg` でエディタへ。
  **消す** = Shift。スタンプ (x, z) を送り、エディタが半径内の個体を落とす(`FoliageInstanceEdit.Erase`)。
- エディタ `FoliageBrushContribution` = 3 相(ギズモ / コンポーネント編集 visualizer と同じ): Begin(最初のスタンプで対象の値を控える)/
  Live(毎フレーム作業列へ反映 → `ApplyRemoteChange`(Undo なし・dirty なし)+ `SceneSyncService.ResyncEntityComponents` でランタイムへ再送
  = **ドラッグ中に見える**)/ Commit(離したら控えへ戻して `ApplyLocalChange` = 1 ストローク 1 Undo)。書ける条件 = 対象がある(無ければ円が赤 + 案内)。
- テスト: C# `FoliageInstanceEditTests`(端数切り捨て・半径内だけ消す)。
- **残りの仕上げ(2026-09-27 実装・実機済)**:
  - **作成導線** = op `foliage.layer <mesh> [--name] [--align-to-slope 0..1] [--cull-distance]`(Editor): Transform + FoliagePainted の Entity を作って選ぶ
    (メッシュは型を確認 = Prefab 等を指すと個体が描かれない事故を止める)。その後はブラシ(target 5)か Ctrl+クリックで置く。
  - **傾斜に沿う向き** = `FoliagePaintedComponent._alignToSlope`(0..1)。binder が地形の WorldData を参照で渡し、`FoliageScatterGen.slang` の
    ペイントモードが法線へ `AlignedAxes` で寄せる(保存値は {x,y,z,yaw,scale} のまま = データ形式は変えない)。
  - **個体の選択 / 移動 / 消去 / 追加** = `FoliagePaintedEditVisualizer`(ComponentEditVisualizer.md の 3 つ目の標準。カメラから 80 m 以内・2048 個まで
    ハンドル)。クリックで選ぶ → ギズモ(移動 = xyz、回転 = yaw、拡縮 = 一様)→ `WriteInstance`。Delete = `EraseInstance`(末尾詰め)。
    Ctrl+当たりの無いクリック = `HandleWorldClick` で物理の当たりに 1 個置く(選んだ個体の yaw/scale を引き継ぐ)。書き戻しは汎用の
    `ComponentFieldsChangedMsg`(= 3 相・Undo 1 件)。
  - 実機(PL_TerrainBaseline): `foliage.layer /Game/Huge_Icelandic_Lava_Cliff_siEoZ_Mid/siEoZ_LOD0_TIER2_000.znasset --align-to-slope 1` → ブラシ 1 ストロークで 56 / 105 個・
    ハンドルをクリック → Ctrl+クリックで 57 個目(`[Foliage] クリックで個体を追加: index=56`)→ ギズモの Z 矢印で z 404.96 → 408.66 が document に届く。
    罠: ルート直下の同名 `/Game/siEoZ_LOD0_TIER2_000.znasset` は Static Mesh ではない(何も描かれない)= op に型確認を足した。
  - 未: **差分送信**(Live のたびに `_instanceData` 全量を再送 = 数万個で重い → 変わった範囲だけ送る IPC)・複数選択・傾斜の実機目視(平地で確認したのみ)。

### 13.10 セクタ差分ライブ反映(2026-09-27 実装)= 生成物レイヤーの変更を全体 cook なしで表示へ
**問題**: 地形スプライン(道・川)を動かすたびに §8.2 (i) の全体ライブ cook(1025² で 1〜3 s・4k² なら数十秒)+ product 差し替え
(GPU 実体・物理の作り直し)が走り、ギズモの Live 追従に耐えない。§4.3 の契約(局所 / 有限範囲 / 大域)どおり、変わったセクタだけを更新する。

**構造**(cook のロジックを複製しない = 結果は保存 → 再 cook とバイト一致):
- **Zen-TerrainCookHost.dll**(`Engine/Tools/TerrainCookHost`。TextureCookHost と同型の C ABI): 旧 `Zen-TerrainCooker.exe` の本体
  (ソース読み → 編集層スタックの合成 → WorldData → product)を移設。exe は薄皮(`ZenCookTerrain`)。
  `ZenTerrainLiveDiff(oldPath, newPath, onSector, onField)` = **生成物スプラインだけが違う 2 つのソース**を同じ合成コードで合成し、
  (a) 高さが変わったセクタの差(新 − 旧。float32 257²・穴は 0)、(b) Road / Water 距離場の新しい全体場 + 変わった矩形
  (種マスクの差の AABB をハロ ceil(R / spacing) で広げたもの。片方に層が無い = 全体)を返す。
- **エディタ**(`TerrainLiveDiff.cs` + `TerrainEditContribution`): スプライン同期は変更前の `Splines` の深いコピーを
  `TerrainToolState.NotifyTerrainAssetChanged(terrain, previous)` で渡す。契約は「旧 = ランタイムが今表示している生成物(`_liveSplines`)」で、
  全体ライブ cook の完了・保存・初回アタッチ(previous)で揃える。差分は `TerrainLiveDiff.Snapshot`(旧 = 今の中身の Splines だけ差し替えて
  ZNAS 化。Paint 層の bulk は両側同じ = 差に出ない)→ 一時ファイル → DLL → 高さは **TerrainEditBaseAdjustMsg**(§8.2 (e) と同じ
  base 補正 = GPU が dirty セクタを再合成・Slope/Curvature 再計算・祖先間引き・物理/CPU 高さは読み戻しで追従)、距離場は
  **TerrainWorldDataUploadMsg**(§13.5 のペイントと同じノード上書き。触れるセクタ + 祖先ノード)。
- **セッション**: base 補正の宛先は編集セッションなので、地形をアタッチしている間はブラシ OFF でも張らせる
  (`TerrainBrushToolMsg.liveSession` = Field 16 → `TerrainBrushSubsystem::Update` が `EnsureSession`。張れなければ 30 フレーム置いて再試行)。
  書き込み先なしのセッション(layerId 空)は `FinishStroke` で差分を返さない(常に 0)。
- **指紋の分担**: `TerrainLiveCook.ComputeCookOnlySignature` はスプラインの形(点列/幅/種類/層/地形に沿う)を含めない(差分が写す)。
  マテリアル ID を持つスプラインだけは ID ラスタが cook 専用なので形も指紋に入れる = 変えれば全体ライブ cook。
  全体ライブ cook が走行中 / 予約済み・表示中の生成物が不明・寸法が違う(code 6)・失敗 → 全体ライブ cook へ倒す(自己回復)。
- **残る全体 cook 依存**: Occlusion / Flow(大域・粗解像度)・生成物の MaterialID/重み・パッチ(Patches 層)は差分に入れていない
  (保存 → 再 cook か、指紋が拾う変更で全体ライブ cook)。§4.3 の Flow 非同期粗計算は未実装。距離場は全体場を作り直して
  変わったノードだけ送る(O(N) だが 1025² で数 ms。8k² は矩形返しに変える)。
- **テスト**: `TerrainLiveDiffTests`(DLL の差分 = 同じ 2 ソースを `ZenCookTerrain` で焼いた product の物理高さの差とバイト一致・
  触っていないセクタは返らない・DistanceRoad の場のノードが product の 257² chunk のどれかと一致・無変更は空)。DLL 無しは skip。
- **実機(2026-09-27・PL_TerrainBaseline 1025²)**: `Terrain.AddRiverSpline` → ライブ cook なしで「セクタ差分で反映しました(4 セクタ・
  距離場 1 層 23 ノード)」→ `terrain.probe` (256,240) 31.994 → 30.994(= −depth 1)。Entity を (200,200) へ移動 → 「4 セクタ・13 ノード
  (DistanceWater 矩形 [266,647)×[218,695))」→ 旧位置は元の値へ戻り(31.326 / 31.994)、新位置は全体 cook のときと同じ値
  (37.95752 / 37.955566 = 前回の全体ライブ cook と一致)。時間は Debug 未最適化の TerrainCook lib で 2.4 / 3.8 s
  → lib を Debug でも MaximizeSpeed に(TextureCook と同じ)= **788 / 738 ms**(同じ操作・同期の debounce 250 ms の外側)。残る主因は「全体場を 2 回合成 + 全体 EDT」なので、
  次は変わった矩形(スプラインの AABB + ハロ)だけ合成する(§4.3 の局所契約。`ComposeTerrainEditLayersRect` / `RasterizeTerrainPatchLayerRect`)。

### 13.11 名前付き・型付きデータ層(2026-09-27 実装・実機確認済)= Decima の Placement_* / Water_Flow・UE のレイヤー情報
**問題**: ペイント層は Paint0..3 という添字で、名前はアセットごとの表示名だけだった。配置グラフは添字(PlacementWorldDataLayer.Paint0..3)で
読み、型(重み / カテゴリ / 方向)の区別が無い = 「Water_Flow を塗る」「エコトープ ID を置く」が書けない。

**構造**:
- **属性表 = プロジェクトで 1 つ**(`ZenEditor.Terrain/TerrainAttributes.cs`。プロジェクト設定 `<Project>/Config/Terrain.toml`
  = `TerrainAttributeSettings`(2026-09-30 までは専用の `Config/TerrainAttributes.json`)。無ければ既定 4 枚 = 従来と互換)。`TerrainAttribute { Name, Kind(Weight / Id / Vector2), Slot(0..3), Default, Description }`。Vector2 は Slot と Slot+1 を占める。
  検証 = 名前の一意・スロットの範囲と重なり(`Validate`)。読み手は `TerrainAttributes.Current`(cook の CLI も同じファイルを読む。cook は表のファイルを依存に記録し、通らない表では失敗する)。
  UE のレイヤー情報 / Decima のデータ層定義が全体で共有されるのと同じで、地形ごとに名前を持たせない(配置グラフが名前で参照するため)。
  旧 `TerrainAsset.WorldDataPaintNames` は廃止(読み飛ばし)。
- **型 = ブラシの意味**(`TerrainPaintBrush`): Weight = 足す / 引く(従来)。Id = 重み × 筆圧 ≥ 0.5 のテクセルに「塗る値」(ブラシ設定
  `PaintValue`)を置く・Shift で 0(混ざらない・縁は硬さ)。Vector2 = ストロークの向き(半径の 1/4 以上動いたスタンプ間)を
  RG8(128 中心)へ strength × 重みで寄せる・Shift で 128(向き無し)。`TerrainPaintContribution` は Vector2 で 2 スロットを同時に
  塗り・Undo 1 段にまとめる。未確保の層は属性の Default で初期化。
- **配置グラフは名前で参照**: `PlacementGraphNode.Attribute`(名前。空 = 従来の層 index)+ Parameters[1] = Vector2 の成分。
  `PlacementGraphCompiler.Compile(graph, table?)` が cook のたびに表でスロットへ解決(無い名前はコンパイルエラー = 黙って Paint0 に落とさない)。
  wire(PLRC / GPU)はスロット番号のまま = ランタイムは名前を知らない。ノードの層コンボ(`PlacementLayerChoice`)= 派生層 + 属性
  (Paint0..3 は出さない。Vector2 は .x / .y)。
- **パネル**: 「属性」コンボ = 表の並び(`TerrainAttributeChoices`。Vector2 は 1 項目)。表の編集は **Project Settings › 地形の属性**
  (2026-09-30 にパネルから移した。編集のたび検証 → 保存、通らなければ赤字の案内)。熱図は先頭スロット。
- **実機(2026-09-27・Sandbox に Density / Ecotope(Id) / Flow(Vector2 slot 2-3) の表を置いて)**: `Terrain.NextPaintAttribute` →
  「塗る: Ecotope (Id)」→ ドラッグ = 熱図で縁の硬い一様な帯(値 255)。「Flow」→ +X ドラッグ = Flow.x(slot 12)が帯全体で ~255、
  Flow.y(slot 13)は 128 付近(地表の当たりの揺れで ±の斑 → 向きの基準を半径の 1/4 以上の移動に変更)。
- **残**: 4 スロットの上限(product / GPU 16 行のうち Paint 4 枚。8 枚化は product 世代更新)・`PlacementLayerDefinition.DensityLayer` の
  名前参照・属性表の編集 UI の実機目視(DetailPanel の配列行)・Id 属性の凡例(番号 → 色)。~~BiomeAsset の領域指定を Id 属性で書く~~ = §13.18 で実装(バイオーム表の格納属性)。

### 13.12 地形の操作(op)= MCP / CLI から地形を作って確かめる(2026-09-27 実装)
AgentOperations.md の判断軸(AI が作業を完了し、自分で確かめられる)で、地形の代表作業「属性を塗る → 層を整える → 道/川を引く → 結果を読む」を
op だけで通す。契約は `ZenEditor.Operations/Contracts/TerrainOperations.cs`、ハンドラは `ZenEditor.Operations.Headless/Handlers/TerrainOpsHandlers.cs`
(**zen.exe とエディタで同じもの**。2026-10-04。書きはエディタが生きていれば委譲され、開いている実体を変えて dirty・Undo 1 段・
表示への通知・保存。Field の手描きのストローク中は拒否する = Operations.md §3.1)。開いているレベルが要る op(`terrain.spline` /
`terrain.volume` / `foliage.layer`)は `ZenEditor.App/Operations/TerrainOperationHandlers.cs`。純ロジックは `ZenEditor.Terrain/TerrainOps.cs`。
矩形・点列・座標の引数は数値の配列(CLI では従来どおり `0,0,64,64` / `x,z;x,z`。Operations.md §2)。

| op | 何をするか | 実行先 |
|---|---|---|
| `terrain.attributes` | 属性表(§13.11)の一覧 / `--set <json>` / `--add <name> --kind --slot --default` / `--remove`。検証に落ちれば保存しない | headless(エディタ委譲) |
| `terrain.paint <asset> <attr>` | `--image <png>`(グレースケールを地形格子へ最近傍で引き伸ばし)と/または `--value 0..1`、`--mode set/add/sub/max/min`、`--rect x0,z0,x1,z1`、Vector2 は `--component x/y`。エディタ側は保存 + ライブ cook(表示へ) | headless(エディタ委譲) |
| `terrain.layers <asset>` | 層の一覧(合成順・生成層込み)/ `--set <name|id> --visible --locked --alpha --unit --weight-alpha --rename` / `--add-paint` / `--remove` | headless(エディタ委譲) |
| `terrain.sample <asset> "x,z;..."` | in-proc cook(Zen-TerrainCookHost.dll)して合成済み高さ(ワールド Y。`--translation`)と全属性の値を返す = **自己確認**。読むのは保存済みファイル(エディタの未保存の変更は含まない = 先に保存する) | headless |
| `terrain.spline road|river|generic` | 開いているレベルに Transform + Spline + TerrainSpline の Entity を作る(`--points "x,y,z;..."`・`--half-width/--depth/--bank-height/--shoulder/--follow-terrain/--width-scales/--material-id/--closed`)。同期 → セクタ差分で即反映。川は水面(River.md)も出る | Editor(UI スレッド) |

- 既存: `terrain.import-heightmap`(取り込み)・`bake-placement` / `placement.heatmap` / `placement.override`(配置)。MCP では `terrain_paint` 等。
- 「確かめる」の道具: `terrain.sample`(高さ・属性)・`viewport.screenshot` + `console.exec viewport.viewmode 38`(熱図)・`console.exec terrain.probe x z`(物理 vs CPU 高さ)。
- テスト: `TerrainOperationsTests`(契約の登録・定数/画像/矩形/mode/Vector2 の塗り・層の追加/設定/削除・属性表の検証・sample の高さ+属性。DLL 無しは skip)。
- 実機(2026-09-27・PL_TerrainBaseline / T_Saddle・zen CLI 経由): `terrain.sample` = 4 点の高さ+属性(範囲外は outside)・`terrain.layers` headless 1 層 / エディタ委譲では生成層 River 込み 2 層・
  `terrain.spline river --points "150,0,120;…" --half-width 4 --depth 1.5` → Entity 4 が作られ 8 s 以内に彫り+水面が出る(probe(190,160) y=28.55)・
  `terrain.paint … Density --value 0.5 --rect 400,400,700,700` はエディタへ委譲されて保存(90000 texel)→ 直後の `terrain.sample 250,250` が Density=128 を返す(往復確認)。
  罠: Git Bash から `/Game/...` を渡すと `C:/Program Files/Git/Game/...` に化ける(`MSYS_NO_PATHCONV=1` か PowerShell)。
- 残: `biome.*`(BiomeAsset の層/種/viability を名前で編集)・`terrain.spline --entity` で既存の点列を更新・`terrain.paint --expression`(式)・
  Undo 連携(エディタ側の書きは Undo に積まない = `assets.set` と同じ段階 1)・`dryRun` / `change` の before-after(AgentOperations §2〜3)。

### 13.13 ブラシの選択肢 = フォールオフ / 蓄積上限 / 形(マスク)/ 塗り方(2026-09-27 実装)
ロードマップ旧 6「ブラシの選択肢」。**CPU 正本 = `TerrainCook/BrushApply.h`(`TerrainBrushParams` に追加)、GPU = `Passes/TerrainBrushApply.slang`(同式・同順)、
WorldData ペイント = `ZenEditor.Terrain/TerrainPaintBrush.cs`(同じ重み関数を C# に写す)、植生ブラシ = ランタイムが同じ重みを受け入れ確率に使う**
(EditorRuntime が TerrainCook の lib を持つようになった = 以前の「式の写し」は廃止)。IPC = `TerrainBrushToolMsg` Field 17..21 + `TerrainBrushMaskMsg`。

| 選択肢 | 意味 | 効く道具 |
|---|---|---|
| **フォールオフ** `falloff` | 内周(r·h)〜外周 r の重みの落ち方。s = 正規化した距離。Smooth = 1 − smoothstep(s²)(従来・既定)/ Linear = 1 − s / Spherical = √(1 − s²)(丸い山・縁が急)/ Tip = 1 − √(1 − (1 − s)²)(尖り) | 全部(高さ・塗り・植生) |
| **蓄積上限** `buildup`(m)| 盛る/削るで、**ストローク開始時の差分から ± buildup** までしか動かない(同じ場所を往復しても盛り上がり続けない = UE の Clay/Buildup、Photoshop の不透明度に相当)。0 = 無制限。基準はセッションのセクタごとの `strokeStart`(R16_SINT)= ストロークで初めて触るディスパッチの先頭で delta を写す(`TerrainEditSession::BeginStroke` が押した瞬間にリセット) | 盛る / 削る |
| **形** `shape` + マスク | Circle = 円 / **Alpha** = 円の重み × マスク画像(u8。中心 = スタンプ・辺 = 直径・`maskRotation` で回転。外は 0)/ **Pattern** = マスクをワールド XZ に `patternScale`(m)周期で敷き詰めて掛ける(スタンプ位置に依らない = 岩肌・ひび割れの模様)。サンプリングは**手動バイリニア**(サンプラー無し = CPU/GPU 同手順)。マスクは**テクスチャアセット**(ソース画素の R。2026-09-30 までは PNG のファイル選択)をエディタが読み、256² 以下へ最近傍で落として `TerrainBrushMaskMsg` で送る(ランタイム上限 1024²・セッションをまたいで保持・再接続で再送) | 全部 |
| **塗り方** `PaintBlend` | Weight 属性の塗り方(CPU ペイントだけ・IPC 不要 = 押した時点のエディタ状態を使う): Add = 足す(Shift = 引く)/ Set = 「塗る値」へ strength·w·p で寄せる / Max = Set のうち上がる方向だけ / Min = 下がる方向だけ。**塗りの蓄積上限** `PaintBuildup`(0..1)= ストローク開始時の値 ± 上限·255 に収める | 塗る(Weight) |

- 出し分け(`Details/TerrainToolDetails.cs`): 蓄積上限 = 盛る/削るだけ・塗り方/塗りの上限/塗る値 = 塗るだけ・マスク画像/回転 = 形 ≠ Circle・模様の周期 = Pattern。道具の状態(`TerrainBrushToolContext`)が変わったらパネルが `Refresh`。
- 決定性: フォールオフに sqrt が入る(Linear/Spherical/Tip)が、ブラシは元々 GPU が正本で CPU 参照とは丸め境界の 1 LSB を許容する契約(§9 L1-c)なので変えない。Smooth は従来と同式のまま(既定の結果は不変)。
- テスト: RendererTests `TerrainEditGpuTest.BrushOptionsMatchCpuReference`(Linear + Alpha マスク回転 + 蓄積上限が CPU 参照と一致・上限に当たる・ストロークでリセット・マスクが円の一部を 0 にする)/ C# `TerrainPaintBrushTests`(フォールオフの順序・Alpha マスクと回転・Pattern の周期・Set/Max/Min・蓄積上限)。
- 実機(2026-09-27・PL_TerrainBaseline / T_Saddle・zen CLI + `editor.eval` で `ViewportService.SetTerrainBrush/SetTerrainBrushMask` を直接叩いてマウス注入):
  蓄積上限 0.8 m・強さ 1.5 m/スタンプの長いストローク → 開始点の高さ +0.801 m(上限どおり・無制限なら数 m)。
  星形マスク(128²・5 葉)+ Linear・半径 24 m・強さ 6 m の 1 スタンプ → 中心 +6.00 m、葉の方向 18 m で +1.68 m(Linear の式どおり)、葉の間(36°)は +0.00 m(= マスク 0)。
  Pattern(周期 6 m・回転 0.5 rad)のストローク → 敷き詰めた星形の突起が並ぶ(目視)。
  塗る: Density へ Set 200 + 塗りの上限 0.3 + 星形マスク(回転 0.8 rad)→ 星の内側は一様に 76(= 0.3·255)・外は 0(熱図で回転した星が見える)。
- 残: マスク画像のプレビュー(今は文言だけ)・ブラシ円をマスクの形で描く(今は円)・マスクの「ストロークの向きへ回す」・Flatten/Smooth への蓄積上限。

### 13.14 スプラインの仕上げ = クリックで描く / 幅のハンドル / 道路メッシュ(2026-09-27 実装)
ロードマップ旧 7。地形スプライン(道・川)を「パネルの追加ボタン + 詳細の数値」だけでなく、ビューポートで UE の Landscape Spline のように扱えるようにする。

| 機能 | 何をするか | どこ |
|---|---|---|
| **クリックで描く** | 点を選んでいる間の、当たりの無い場所への Ctrl+クリック → 枠組みがカーソルのレイを World の物理(`WorldPhysicsAttachment::CastRay`・表示中の形状 + 地形。Collision.md §3-8)へ落とし、その点へ Auto の点を足す(選んだ点の次 / 末尾)。`IComponentEditVisualizer::HandleWorldClick`(ComponentEditVisualizer.md §2)を足し、`SplineEditVisualizer` が実装 | EditorRuntime `ComponentEditVisualizerSubsystem::HandleWorldClick` / `SplineEditVisualizer` |
| **幅のハンドル** | `TerrainSplineEditVisualizer`(新規・TerrainSplineComponent 用の 2 つ目の標準 visualizer)。各点の断面の左右(半幅 × 点の幅倍率)に箱 + 線(道 = 橙 / 川 = 水色)。掴んでギズモを幅方向(X 軸 = 断面の右)へ引くと `_pointWidthScale[i]` が変わる(`SetPointWidthScaleAt` = 配列が短ければ点数まで 1 で埋める。`Set<名前>` 1 引数は HeaderTool の setter 規約に当たるので別名)。書き戻しは枠組みの `ComponentFieldsChangedMsg` → エディタの同期(§13.8 `WidthScaleAt`)→ セクタ差分で地形へ | EditorRuntime `Visualizers/TerrainSplineEditVisualizer.cpp` |
| **道路メッシュ** | `SplineMeshFeature`(Renderer・新規)= スプライン沿いの不透明の帯メッシュ(断面 9 頂点・**頂点ごとの高さ**・差分から法線・uv = (幅 0..1, 弧長 / `_roadUvTile`))を MeshFeature の通常インスタンスとして積む(G-Buffer / 影 / ピッキングは普通のメッシュ)。TerrainSplineComponent(Road)の `_roadMesh` / `_roadMaterial`(TResourcePtr<ResMaterial>。未設定 = 結線層の fallback)/ `_roadMeshLift`(0.05 m)/ `_roadUvTile`(4 m)。binder は川と同じ `RiverBinder.cpp`(TerrainSplineComponent の binder は型につき 1 つ)で、路面の各頂点の高さ = 地形の物理高さ + lift(道路層で均された面に沿う)。地形の高さが変わったら川と同じく `NotifyTerrainHeightsChanged`(ブラシ / 差分 / 侵食)で作り直す。マテリアルの Ready / Reloaded で再同期 | Renderer `SplineMeshFeature.h/.cpp`・RenderIntegration `RiverBinder.cpp` |

- テスト: RendererTests `SplineMeshRibbon.FollowsPerVertexHeightsWithTiltedNormalsAndTiledUv`(頂点ごとの高さ・法線の傾き・uv・巻き)/ `SplineMeshFeatureGpu.AcquireReplaceAndReleaseRunWithoutValidationErrors`。
- 実機(2026-09-27・PL_TerrainBaseline / T_Saddle・`terrain.spline road` で作った道 + `editor.eval`(`ViewportService.SetGizmoMode` / `ISelectionService`)+ マウス注入。
  スクリーンショットの色でハンドル位置を拾う = scratchpad `png_find.py`):
  道路メッシュ = op 直後に `Road mesh: sections=88 sampler=1 material=0`(fallback マテリアルの市松)の帯が地形に沿って出る(スクショ road_mesh.png)。
  クリックで描く = 末尾の点のハンドルをクリック → 地形を Ctrl+クリック → ランタイム `[Spline] クリックで点を追加: index=3 world=(400.1, 23.4, 149.9)`(物理の当たり)→
  エディタの document の `_points` が 3 → 4(`ComponentFieldsChangedMsg` Begin/Commit)→ 道路メッシュも延びる。
  幅のハンドル = 末尾の右ハンドルをクリック → ギズモ(World 空間 = 軸は世界。Local なら X = 幅方向)を引く → `_pointWidthScale` = [1, 1, 1.677] が document に届き、帯の端が広がる(Live 30Hz)。
  罠(自動化側): `RuntimeChannel.On<T>` は**型ごとに 1 ハンドラ**(後勝ち)= eval から `On` を呼ぶと本来の受け手(ComponentFieldsSyncContribution)が外れる。
  eval で UI スレッドの完了を `GetResult()` で待つとエディタが固まる(セッションは UI 側)。
- 残: 道路メッシュの断面形状(縁石 / 路肩の別マテリアル・複数 slot)・スプライン沿いのメッシュ配置(フェンス等 = SplineMeshFeature の再利用 or 配置入力語彙 §13.15)・幅ハンドルのドラッグ中のライブ反映は既存の 30Hz Live 経路・川の幅ハンドルは水面幅(法肩を含まない)。

### 13.15 配置の入力語彙 = 地形ボリューム(2026-09-27 実装)/ スプライン沿い配置・メッシュ表面・点群取り込み(計画)
ロードマップ旧 8。配置グラフ(§5.3)の入力は WorldData の属性(名前付き §13.11)なので、「配置の入力語彙を増やす」= **属性を書く手段を増やす**こと
(UE PCG の Volume / Spline Sampler / Surface Sampler、Decima の Placement Volume に相当)。

**地形ボリューム `TerrainPatchComponent`(実装済)** = Entity の Transform で地形の上に置く足跡(楕円 / 角丸矩形・半サイズ・減衰帯・priority)。
| 効果 | 欄 | 焼く先 |
|---|---|---|
| 属性ペイント | `_paintAttribute`(名前)/ `_paintValue` 0..255 / `_paintBlend` Set・Add・Min・Max | WorldData Paint スロット(`TerrainPatch.PaintSlot`)。cook = `RasterizeTerrainPatchPaint`(bulk の上に足跡の被覆率で塗る。bulk が無ければ 0 から) |
| 高さ | `_affectHeight` + `_heightBlend`(目標 = Entity の Y / Additive = `_heightOffset`) | 既存の Patches 層(`TerrainPatch.HeightValue/Blend`)。層 "Volumes"(Kind = Patches)を同期が自動で足す |
| マテリアル | `_materialId`(255 = 変えない)/ `_weightScale` | 既存の Patches 層のマテリアル ID |

- 経路: レベルの TerrainPatchComponent → `TerrainPatchSyncContribution`(App。スプライン同期と同じ 250 ms デバウンス)→ `TerrainPatchSync.Apply`(Terrain。Tag = "patch:<entity>/<component>"・名前 → スロットは `TerrainAttributes.Current`)→ `TerrainAsset.Patches` → `TerrainToolState.NotifyTerrainAssetChanged(terrain, splines, previousPatches)` → セクタ差分(§13.10。`ZenTerrainLiveDiff` が **属性ペイントの旧新も比べて GPU スロット 10..13 の変わった矩形を返す**)/ ライブ cook。
- 見た目: Engine の `TerrainPatchVisualizer`(`viz.TerrainVolume`。足跡の外縁 + 減衰帯の内縁 + 中心の十字)。ギズモは Entity の Transform(移動・Y 回転・XZ スケール = 半サイズ)。
- op: `terrain.volume --center x,y,z --half-size 16,16 [--shape ellipse|rect] [--attribute Density --value 0 --paint-blend set|add|max|min] [--height --height-blend set|add|min|max --height-offset] [--material-id] [--rotation] [--falloff] [--priority] [--name]`(Editor)。
- 使い方の例: 「この範囲に木を生やさない」= `--attribute Density --value 0`(Set)。「湖の周りを草地に」= `--attribute Ecotope --value <id/255>`。「広場を平らに」= `--height --center x,<目標高さ>,z`。
- テスト: TerrainCookTests `TerrainPatchPaint.*`(Alpha の中 / 減衰帯 / 外・Additive・Min/Max・priority・スロット違い / 塗らないパッチ)/ C# `TerrainPatchSyncTests`(TRS の換算・属性名 → スロット・Patches 層の自動追加・手置きの温存・無変更 = false・Clone)。
- 実機(2026-09-27・PL_TerrainBaseline / T_Saddle・zen CLI): `terrain.volume --center 256,0,256 --half-size 30,30 --attribute Density --value 1` → 熱図(viewmode 38)に減衰帯つきの円盤・高さは不変(probe 34.108 のまま)。
  `--center 150,60,380 --half-size 20,20 --shape rect --height` → probe(150,380) 17.53 → 60.00 m(Set)、足跡の輪郭(橙)が出る。
  2 個目 `--attribute Ecotope --value 0.5 --rotation 30` → `live diff paint slot 11 rect [681,840)x[310,491)`・「0 セクタ・層 1 枚 6 ノード・113 ms」= セクタ差分の速い経路。
  直した罠: cook 専用の指紋がスプライン/パッチ**ごとに**マテリアル ID を積んでいた = 材質なしの生成物を足すだけで全体ライブ cook に落ちていた → マテリアル ID を持つものだけ入れる(`CookOnlySignatureIgnoresDiffablePatchChanges`)。
  `RequestLiveCook` の理由を Debug ログに出すようにした(「ライブ cook を予約: …」)。

**計画(未実装)**
- **スプライン沿い配置**(フェンス・街灯・防護柵 = UE Spline Mesh / PCG Spline Sampler): `SplineInstancerComponent`(メッシュ・間隔・オフセット・接線に向ける・乱れ)→ binder が SplineComponent の弧長で個体列を作り FoliageFeature(FoliagePainted と同じ経路)へ。焼かない(ランタイム生成 = 軽い)。
- **メッシュ表面の散布**(崖の上の草・屋根の苔 = PCG Surface Sampler): `MeshSurfaceScatterComponent`(対象 StaticMesh・種メッシュ・密度・法線条件)。三角形面積で重みづけした決定的サンプリング(整数ハッシュ)。cook 時に ResStaticMesh の CPU 頂点が要る(product に位置ストリームを残す)。
- **点群の取り込み**(Houdini / 外部ツール): `placement.import-points <level> --csv <file> --mesh <asset>`(列 = x,y,z[,yaw,scale])→ FoliagePaintedComponent の Entity(既存のペイント植生と同じ保存形 = 台帳/描画/衝突がそのまま効く)。Houdini 側は CSV/JSON を出すだけ。
- 属性の逆流(配置 → 属性: 木の根元の Wear など)は §6.3 の副作用(rootPatch)で既存。

### 13.16 基盤の残(2026-09-27 時点の棚卸し・計画)
ロードマップ旧「基盤」。どれも大きいので、ここでは「何が無くて、何から着手するか」だけ固定する。

| 項目 | 今 | 次の一手 |
|---|---|---|
| **ストリーミング** | 地形は全ノード常駐(§9 L1-b「ノードテクスチャ常駐」。**2026-09-27: 層ごとの Texture2DArray(ノード = スライス)へ移行済 = §4.4**)、焼き込み配置は**全セクタ常駐**(§6.6 のセル連動は計画のまま・未実装。`PlacedInstancesBinder.cpp` の注記どおり。2026-09-28 訂正: 以前ここに「§6.6 = 実装済」と誤記していた)、テクスチャは全ミップ常駐 | (1) 地形ノードテクスチャをセクタ単位で常駐/退避(配列をプール化してスライスを常駐枠にする。WorldData の R16 高さは残す = 物理/配置の真実、地表合成のマテリアル層だけ退避)。(2) テクスチャのミップストリーミング(Megascans 4K〜8K を入れると必須。MegascansIntegration.md §3 の決めていないこと)。(3) 予算 = §6.6 の品質 tier と同じ表で |
| **ハッシュ対象**(差分再焼きの dirty 判定 §6.1) | `PlacementIncrementalTest` で「ランダム編集列 = 全体再焼きとバイト一致」。dirty の入力 = WorldData 層 × mip・バイオーム・レイヤー定義・台帳・8 近傍(相 B) | 名前付き属性(§13.11)と地形ボリューム(§13.15)が書く Paint スロットを **配置グラフが参照している層だけ** dirty 対象に入れる(今は Paint0..3 全部 = 触っていない属性の変更でも再焼き)。`PlacementGraphCompiler` が使用層の集合を出しているので、それを `bake-placement` の dirty 判定へ渡す |
| **AgentOperations 段階 1** | 地形/植生 op 群(§13.12・§13.15・§13.9)は Description・hint・`assets.find` 誘導・型確認まで。`terrain.sample` = 自己確認。`editor.eval` の `Api.Services` | 残 = `dryRun`(何が変わるかを返す)・`change` の before-after(paint / volume の触れたテクセル数はある)・失敗時の `fixit`。順序は AgentOperations.md §11 のまま(段階 1 の「代表作業 1 本」は ScriptData → playtest。地形側は §13.12 の「属性を塗る → 層を整える → 道/川を引く → 読む」が通っている) |
| **Megascans** | 手で取り込んだ 1 アセット(岩)で植生ブラシまで確認 | **Docs/Design/MegascansIntegration.md**(取り込みの契約・出力・実装の段・op)|
| **再ロードのヒッチ / ちらつき**(2026-09-27 計測)| 1 回の再ロードで GPU 実体生成 191 ms(Extract)+ コリジョン結線 314 ms(Sim)。退役世代の復活による二重生成は修正済み(`RenderTerrainSystem::IsRetiredGeneration` / `RenderResourceBridge::FindTerrain`) | **Docs/Design/ResourceGenerationSwap.md**(準備 → 旧世代継続 → フレーム境界で切り替え → 遅延破棄の契約。未実装)|

### 13.17 焼き込み配置をエディタの編集に追従させる(2026-09-28 実装)
ユーザー指摘「塗っても木がでない」→ 設計の評価で「焼き込み配置がエディタで入力の変化に追従しない(焼き直しは CLI / 地図の Bake を明示的に叩いたときだけ)」を最大の欠けとした。
地形のライブ cook(§8.2 (i))/ セクタ差分(§13.10)と同じ作りで閉じた。

- **焼き設定の記録**: 焼くたびに product の隣へ `<product>.bake.json`(`PlacementBakeRecord`: Biomes / Seed / Terrain)を書く。今までバイオームの組は焼くたびの引数にしか無く、自動焼き直しが同じ組で焼けなかった。記録の無い product(一度も焼いていない / 導入前の焼き)は自動では焼かない = 一度 Bake Placement で焼くと以後は自動(案内をログに 1 回)。
- **地形の中身が変わった通知**: `TerrainToolState.TerrainContentChanged(AssetId)`。塗り / 生成物(`NotifyTerrainAssetChanged` の中で出す)と、高さのストローク / Undo / 層の操作(`TerrainEditContribution.MarkTerrainDirty`)の両方から出る。
- **ライブ焼き(未保存)**: `PlacementLiveBakeContribution`。通知から 600 ms 待って、メモリ上の地形をスナップショット → cook(`TerrainLiveCook`)→ `PlacementBakeRunner.RunLive`(前回結果 = 直前のライブ焼き / 無ければコンテンツの product との**差分焼き**)→ `Intermediate/PlacementLive/<level>/liveN.znasset` → `SendSceneRegisterAssetPathAsync(productId, live)` でランタイムが差し替え(当たり判定も付け直し)。コンテンツは書かない・副作用(占有 / 根元パッチ)の書き戻しもしない(§10 の循環を編集中に回さない)。同時に 1 本・走行中の変更は終わった後にもう 1 回。レベル(台帳)とバイオームは保存済みを読む。
- **保存で確定**: 地形の保存(`IAssetManager.Saved`)→ `IPlacementMapSource.BakeAsync(..., allowUnsavedLevel: true)`(地図の Bake と同じ本焼き = コンテンツの product + 副作用の書き戻し)→ `NotifyExternalOverwrite(productId)` でランタイムがコンテンツの product を読み直す。レベルが未保存でも確定する(レベルから読むのは台帳だけ = 保存済みの台帳)。本焼きの書き戻しで来る地形の保存通知は無視(二重に焼かない)。
- 実測(Debug・PL_TerrainBaseline・B_Trees 2 層・956 個体): 地形ボリューム(+25 m の台地)を置く → 2 秒後に 6 セクタを焼き直し(1.1 s・バックグラウンド)→ 台地の縁の木が消える。消すと同じ 6 セクタで元の 959 個体に戻る(決定的)。保存 → 本焼き 16 セクタ・959 個体・占有を書き戻し。ランタイムの当たり判定の付け直し ≈ 40 ms(956 Body・Debug のログ時刻差 = フレーム停止時間ではない。§13.17.1)。
- テスト: `ZenEditor.Tests` `PlacementBakeRecordTests`(記録の往復・壊れた記録は null・通知が両経路で出る)。
- **塗り → 木**は、これに加えて**配置レイヤーが塗りの属性を読んでいること**が要る(B_Trees は 2 層とも密度ペイント層 = なし・グラフなし = 塗っても変わらない)。読み手の可視化 / 名前参照への統一は設計評価の 2・3(未着手)。
- 残: 実行時(Runtime tier)のレイヤーは従来どおり BiomeComponent がその場で読む(焼きは関係しない)。

#### 13.17.1 反映側の問題と進め方(2026-09-28 レビュー反映)
> 状態: (1)〜(3) は §13.17.2 で実装済。World Partition 連動の常駐・退避は未完(別管理)。下は実装前の分析として残す。

焼く側は差分(変わったセクタだけ)になったが、**読み込み・反映・破棄**は全体のまま。オープンワールド対応として完成とするには、この 3 つもセクタ単位にする。
- **事実(コードで確認)**:
  - 物理: product の世代が変わると `ValidatePlacedProducts` → `UnbindPlacedInstances`(全 Body を外す)→ `TryBindPlacedInstances`(全 Body を作る)。形状の準備待ち / 失敗の間は当たり判定が無い。
  - 描画: `PlacedInstancesRenderBinder::Sync` は正本が再ロード待ちだと「旧世代は描かない = 範囲を返して Ready を待つ」= **旧配置が消える時間がある**。Ready 後は全セクタのレコードを集め直して全範囲を再アップロード。
  - ロードも全セクタ(World Partition 連動のセクタ常駐は未実装 = §6.6 は計画。ゲーム実行中の読み込みもこの経路 = 実行時の負荷から除外できない)。
  - product はすでにセクタ単位(`PlacementSectorRecord`: チャンク + `inputHashLow/High`)。問題の中心は「読み手が全体を一括更新すること」。
- **数字の扱い**: §13.17 の「≈ 40 ms」は Debug のログ時刻差(物理の結線だけ)で、フレーム停止時間ではない。描画の収集・アップロードは未計測。「数百万個体で秒単位」も推定で実測ではない。
- **契約(計測に関係なく直す)**: 新しい世代の準備が整うまで**旧配置(描画 + 当たり判定)を保持**する。準備待ち・失敗で途切れさせない(ResourceGenerationSwap.md §2 と同じ。採用単位 = 描画 + 物理)。
- **差分の判定**: 入力ハッシュだけでは足りない(台帳・型の参照先 = メッシュ / マテリアルの差し替え・型テーブルの並びで結果が変わる)。読み手は**結果**の同一性で比べる(セクタのレコード列 + 型テーブルの参照先。焼きが結果ハッシュを書くか、ロード時に計算する)。
- **進め方**: (1) 計測を足す(物理の除去 / 生成 / 登録、描画の収集 / アップロード、フレーム全体 = `stats.FramePhases`)→ (2) 描画・物理をセクタ単位で保持(セクタごとの範囲 / Body 群)し、旧配置を保持したまま差し替える → (3) 変わったセクタだけを準備して同期点で採用。GPU 操作は何でもワーカーへ移せるわけではなく、Body の公開 / 除去もただではない = **同期点の実測と予算は最後まで要る**。

#### 13.17.2 セクタ単位の保持・差分準備・世代切り替え(2026-09-28 実装)
§13.17.1 の (1)〜(3) を実装した。**World Partition 連動のセクタ常駐・退避は今回の範囲外 = 未完**(ロードは今も全セクタ。下の「未完」)。
- **同一性**: `ResPlacedInstances` がロード時(ローダースレッド)にセクタごとの**結果ハッシュ**(セクタ座標・高さ範囲・個体数・16 B 個体列)と**型マスク**(そのセクタに現れる型)を計算する。セクタの署名 = 結果ハッシュ × salt × 現れる型の署名(`PlacedSectorDiff.h`・純関数)。型の署名は消費者ごと:
  - 物理 = メッシュの資産 ID + **世代** + 当たりのハッシュ + 形状の種類。
  - 描画 = メッシュの資産 ID + **世代** + GPU 実体 + マテリアルの資産 ID と**世代** + 解決済みスロット(PSO / パラメータ位置。資産の世代が同じでも cook 完了で変わる)。
  - 同じ資産 ID のまま読み直されたメッシュ / マテリアルは、その型を含むセクタだけが変わる。焼きの入力ハッシュは使わない。
- **保持**: 物理 = セクタごとの Body 群、描画 = (型, セクタ) ごとの `FoliageFeature` 範囲。
- **準備と採用**: `WorldPlacedGenerationAdoption`(World サブシステム・FrameBegin priority 110)が、component の世代と正本を比べ、新世代を消費者(描画 binder・物理)に準備させる。
  - 物理の準備 = 変わったセクタの Body を**公開せずに**作る(`PhysicsWorld::CreateBodyUnpublished`)。
  - 描画の準備 = 型の解決(GPU 実体・マテリアル)。
  - 全員 Ready で `component.SetPlaced(新世代)` = 採用。各消費者は自分の同期点で準備済みの差分だけ差し替える。物理は旧 Body の一括除去 + 新 Body の一括公開(`DestroyBodies` / `PublishBodies`)。
  - 準備中は旧配置(描画 + 当たり)のまま。連続した焼き直しは最新へ集約(古い準備は破棄 = 古い結果へ戻らない)。失敗(Body を作れない等)は採用しない = 旧配置を保持し、同じ世代は再試行しない。
  - 採用判断の無い World(テスト / ヘッドレス)では、物理も描画も正本へ差分で進む。
- **罠(実機で発覚・修正済)**: 準備のやり直しで形状の参照を先に返すと、非同期構築中 / 直後の形状が参照 0 で破棄されて再構築の空回りになり、永久に Preparing になっていた。新しい参照を取ってから旧い参照を返す。同期構築のテストでは出ないので、非同期構築のテストを足した。
- **テスト**:
  - EngineTests `PlacedSectorDiffTest`(署名は現れる型だけを混ぜる・差分)。
  - PhysicsTests `PlacedSectorReloadTest`:
    - 総セクタ 4 → 64 でも 1 セクタ変更の作り直し Body は同じ 8 個。
    - 中身が同じ新世代は作り直し 0。
    - 同じ ID のメッシュ読み直しで該当セクタを作り直す。
    - 準備中は旧のまま・連続は最新へ集約・失敗は旧を保持。
    - 非同期構築でも採用まで進む。
    - Body 上限で作れない = 旧を保持し再試行しない。
- **実測**(Debug・PL_TerrainBaseline 16 セクタ・+25 m の台地ボリューム・ログの計測値。フレーム停止時間そのものではない):

| 焼き | 変更 | 物理(旧 → 新) | 描画(旧 → 新) |
|---|---|---|---|
| x1(956〜959 個体) | 16 セクタ焼き直し・結果が変わったのは 4 セクタ | 除去 1.9 + 作成・登録 4.0 ms(全 Body)→ 0.46 ms(221 除去・218 公開) | 全 16 セクタ 1.0 ms 前後の収集 + 再アップロード → 4 セクタ 2.4〜3.2 ms |
| 連続編集(置く → 焼き中に消す) | 4 セクタ → 4 セクタ | 0.45 ms → 0.48 ms、最終 959 Body = 元と同じ | 4 セクタずつ、最終 221 レコード = 元と同じ |
| x16(10803 個体) | 4 セクタ | Body 上限(4096)で新世代の Body を作れず**採用しない**(旧配置を保持) | 同左(採用されないので旧のまま) |

- **未完 / 別管理**:
  1. **World Partition 連動のセクタ常駐・退避**(§6.6 は計画)。今回の差分反映とは別の課題として管理する。ロード・常駐は今も全セクタ。
  2. **物理の Body 上限**: `PhysicsWorldDesc::maxBodies = 4096`。焼き込み配置の当たりは上限で打ち切られる(x16 は 10803 個体中 4080 Body)。世代切り替えは旧と新が同時に存在するので、上限の余裕が無いと差分でも入れ替えられない(x16 は採用されない)。上限の設計(静的な配置の当たりを別の器にする / 上限を設定可能にする)は未着手。
  3. **描画の 1 範囲 = 1 compute パス / フレーム**: (型, セクタ) ごとの範囲にしたので、範囲数 = 型数 × セクタ数。広いワールドではまとめる仕組み(複数セクタを 1 パスで)が要る。World Partition の常駐と一緒に扱う。
  4. ~~描画の余分な全セクタ取り直し~~ **修正済(2026-09-28)**: 原因 = 採用時に適用した描画の準備が、準備の後に引き直されたマテリアルの結線(パラメータ位置 / シェーダコスト)より古かった。描画の型の結線が古いまま残り、次の同期(塗り = 地形の再登録で同じ entity が再同期される)で「型が変わった」と見えて全 16 セクタを取り直していた(1 回約 10 ms)。対処 = 採用時に型を解決し直して準備の署名と比べ、違えば準備を捨てて今の結線で差分を作り直す(`PreparedTypesStillCurrent`)。あわせて解決済みスロットを型の署名に入れた。実機: 塗りでの描画の取り直し 16 セクタ → 0、起動直後の採用も 16 セクタ × 2 → 空の差分(0.09 ms)。塗り → 木(変更 4 セクタ・削除 12 → 1 セクタ)も従来どおり。

### 13.18 バイオームと植生セットの分離(2026-09-28 実装・実機確認済)
**問題**: `BiomeAsset` が「空間の意味」(priority / blend = 領域の性質)と「何が生えるか」(レイヤー = 中身)を 1 つに持ち、生える場所は
レイヤーごとの数値 `BiomeId`(255 = どこでも)で WorldData の BiomeId 層と比べていた。その層を書くエディタの道具は無く(ブラシ / ボリューム /
`terrain.paint` は Paint0..3 の属性だけ)、領域の欄(priority / blendRange / blendNoise)はどこからも読まれていなかった = バイオームは実質死んでいた。

**構造**(§5.1):
- バイオーム表(`Config/Biomes.json`)= 名前 + ID + 色 + 格納属性。植生セットは `Biome` に名前を書くだけ。
- recipe v2(`PlacementRecipe.h`): exclusionGroup の後ろの pad の先頭 u8 を `biomeLayer`(格納層)にした。native は v1 も読む(= BiomeId 層固定)。
  層ハッシュは既定(BiomeId 層)のとき従来どおり = 既存の焼き結果 / 入力ハッシュは変わらない(`PlacementDeterminism` の golden そのまま)。
- 焼き(`PlacementBake.cpp BiomeAllows`)と GPU 実行時(`FoliageScatterGen.slang` の `gScatter.biomeSlot` = 旧 pad)が格納層を読む。
- cook の stamp にバイオーム表 + 属性表のハッシュを含めた(設定はアセットでない = 依存記録に乗らない。表を変えると植生セットが再 cook)。
- 名前の変更(エディタ側): `BiomeAsset` → `VegetationSetAsset`・エディタ / cooker / provider / 地図の選択(`VegetationSets`)・表示名 "Vegetation Set"。
  保存に乗る名前は据え置き: 型の正典名 "Zen.Biome"・`<product>.bake.json` のキー "Biomes"・C++ `ResBiome` / `BiomeComponent`(追加メニューは
  "Landscape/Vegetation Set (Runtime)" に変更)。旧 `PlacementLayerDefinition.BiomeId` / `Priority` / `BlendRange` / `BlendNoise` は読み飛ばし(再保存で消える)。
- 操作: `terrain.biomes`(一覧 / `--attribute` / `--add --id --color --description` / `--remove` / `--set json`)・`terrain.paint <T> <attr> --biome <name>`・
  `terrain.volume --biome <name>`・`bake-placement --sets`(旧 `--biome`)・`placement.heatmap --set`(旧 `--biome`)。
- UI: 植生セットエディタの上に「Biome」ドロップダウン(表の名前 + 「どこでも」。表に無い名前は「未定義」で残す)。Terrain パネルの塗るモードで、
  選んだ属性がバイオームの格納属性ならブラシの「塗る値」を**バイオーム名で選ぶ**行が出る(選ぶと塗る値 = ID)。
- テスト: PlacementCookTests `BiomeFilterReadsConfiguredLayer` / `BiomeFilterWithoutLayerPlacesNothing` / `PlacementRecipe.RoundTrip…`(v2 と v1 互換・範囲外の層を拒否)、
  ZenEditor.Tests `BiomeTableTests`(解決・検証)/ `TerrainOperationsTests.Biomes_EditTable_AndPaintByName` / `PlacementReferenceTests`(recipe v2 のバイト配置)。
- **実機**(Sandbox `PL_TerrainBaseline` / `B_Trees`): `terrain.biomes --attribute Ecotope --add Forest` → B_Trees の Biome = Forest で保存 →
  `terrain paint T_Saddle Ecotope --biome Forest --rect 192,192,320,320 --no-save` → ライブ焼き = 16 セクタ焼き直し・**16 個体**(塗った四角の中だけ。
  物理 959 → 16 Body・描画 4 セクタ)→ 別の場所を塗る = 1 セクタ・21 個体。植生セットエディタのドロップダウン(「Forest (ID 1 · 森)」)と
  Terrain パネルのバイオーム行(Forest を選ぶ → 塗る値 1)を目視。確認後はサンプルを元に戻した(Biomes.json は削除)。
- 残: 重なりの priority / 境界ブレンド(BiomeWeight 層の書き手)・Id 属性の凡例(熱図をバイオーム色で)・実行時層(BiomeComponent)のバイオーム制限の実機目視。

### 13.19 地形解析層 Relief / SunExposure(2026-09-29 実装・実機確認済)= Frostbite GDC 2023 の Topology Analysis
**背景**: Frostbite の地形手続きツールの「地形解析」(Slope / Height / Curvature / Relief / Sun Exposure / AO)のうち、Zen に無かった 2 つ。
どちらも「塗らなくても地形から決まる」層で、植生の条件(尾根に松・谷にシダ・日向に草・日陰に苔)にすぐ効く。

**層**(WorldData スロット 16 / 17 = 末尾に追加。既存の番号は動かさない):
- **Relief** = その点の高さ − 半径 `ReliefRadius`(既定 32 m)の正方窓の平均(穴は数えない)。u8 = 128 + round(clamp(差 / `ReliefRange`, −1, 1) × 127)
  (既定 ±8 m で飽和)。累積和で O(1)/テクセル・0.5 m のまま計算。一様な斜面は 128(= Slope とは別の情報)。
- **SunExposure** = 日の出〜日の入りを `SunSamples`(既定 8)等分した太陽で平均した max(0, n·L) × 日向(0..1)。太陽の方位 = 正午の方位 `SunNoonAzimuth`
  (度。+X = 0、+Z へ回る。既定 −90 = −Z 側)+ 時角、仰角 = `SunNoonElevation`(既定 60°)× cos(時角)。日向は Occlusion と同じ水平線走査
  (`ComputeTerrainHorizonTan`・走査 `SunScanRange` 既定 64 m・軟帯 0.05)。2 m 格子で計算 → 0.5 m へ最近傍(Occlusion と同じ規則)。
- 純関数 = `TerrainCook/TopographyBuild.h`(Build / Update。差分更新 == 全体計算のバイト一致)。パラメータ = `TerrainAsset` の 6 項目(既定は cook ホストと一致)。

**配線**(16 → 18 スロット):
- product `TerrainNodeRecord` Field 23 / 24 = `reliefChunk` / `sunExposureChunk`(product 版が変わる = 地形は再 cook)。
- `TerrainWorldDataLayer`(cook)14 / 15、`TerrainWorldDataSlot`(Engine)・`PlacementWorldDataLayer`(C++ / C#)16 / 17。
  C# の `PlacementWorldDataLayer.None` は 16 → 18(既定値なので保存されない = 既存アセットに影響なし)。
- GPU 行 `TerrainWorldDataRowGpu` 64B → 72B(18 列)。`WorldData.slang` の行ストライドとスロット定数。デバッグ表示(表示モード 38 + `viewport.terrainworlddata 16 / 17`)。
- 配置: 焼き(`PlacementBakeHost` の層 → chunk)・配置グラフの WorldData ノードの層の選択肢(列挙から自動)。
- **GPU の viability(実行時層)の層の対応表を恒等にした**: 旧 `PlacementWorldDataLayerToSlot` は 0..3(Height / Slope / Curvature / MaterialId)だけを写し、
  Flow / Occlusion / Distance* / Occupancy / Paint0..3 / BiomeId / BiomeWeight は常に「層なし」だった(= 実行時層がそれらを読めなかった)。今は全 18 層を読む。
- ライブ差分(スプライン / ボリュームの変更)は高さが変わったセクタの外接矩形 + ハロで Relief / SunExposure を再送する(距離場と同じく全体場を渡す =
  エディタが祖先ノードを作り直せるように)。ブラシの GPU セッション中は Occlusion と同じく未更新(保存 / 全体ライブ cook で反映)。

**直した cook キャッシュの穴**: 地形の cooker のスタンプが exe(`Zen-TerrainCooker.exe` = DLL の薄いラッパ)のものだったので、DLL だけ作り直すと
「ソースがバイナリより新しい → exe のバイナリハッシュへフォールバック」でキーが変わらず、共有キャッシュから旧レイアウトの product を掴んでいた(実機で発覚:
product の decode 失敗)。スタンプを実装 DLL(`Zen-TerrainCookHost.dll`)のものにした(`TerrainCooker.CacheStamp`)。

**テスト**: TerrainCookTests `Topography.*` 6 件(量子化・丘は正 / 窪地は負 / 斜面は 128・日向の斜面 > 平面 > 背を向けた斜面・壁の影・差分 == 全体)。
ZenEditor.Tests `TerrainCookToolTests`(chunk 数 + 道路の切り通しの Relief < 128 / パッチ頂上 > 128)。
**実機**(Sandbox `PL_TerrainBaseline`・表示モード 38): Relief = 尾根の頂が赤(周りより高い)・尾根の麓が青・平地が中立。SunExposure = 太陽(−Z)に背を向けた急斜面が暗く、
開けた平地が明るい。地形の再 cook で 23 ノード × 12 chunk + 物理 = 277 chunk。
**残**: 植生条件のプリセット(プリセットは傾斜 × 高度 × 密度だけ = Relief / SunExposure はグラフで使う)・ブラシ中のライブ更新・太陽の向きを太陽 / 空の設定と連動。

### 13.20 属性 / マテリアルのスタック(2026-09-29 実装・テスト済・実機未)= 高さと同じ見せ方
> **後継 = Docs/Design/TerrainFields.md**(2026-09-29 仕様確定)。属性とマテリアルを共通の Field 編集システムへ統合し、この節の「マテリアルのスタック」・固定ペイントスロット・旧 ID 経路は最終形から削除する。属性のスタックの行(目・錠)は Field のスタックの土台になる。

**背景**: Decima / UE / Frostbite の地形 UI は同じ形(モード → 書き込み先の一覧 → ブラシ → 熱図)に収束していて、違いは「スタックの単位」だけ
(UE = 高さと重みを 1 つのレイヤーに同梱 / Frostbite = ラスタごとに Base・UserInput・Autopaint・フィルタのスタック / Decima = 高さのスタック + データ層)。
Zen は高さだけがスタック(目・錠・順序・手描き / 生成物)で、属性は「bulk 1 枚 + ボリューム」、マテリアルは編集層に同梱なのに見えなかった。
新しい UI 部品は足さず、**高さのレイヤー行と同じ部品**(EditorGroups の outlinerRow・目 = ToggleButton.eye・錠・種類の印・名前・状態)で両方を出す。

**属性のスタック**(塗りモード。選んだ属性ごと。上 = 後に適用):
- 行 = **ボリューム**(生成物 = 水色・歯車。地形ボリュームの属性ペイント = `TerrainPatch.PaintSlot`。錠は押せない)→ **手描き**(ペン。
  `WorldDataPaint[slot]` = 塗るブラシの書き込み先 = 選択の塗り。描けないと警告色)。
- 状態 = `TerrainAsset.AttributeLayers`(`TerrainAttributeLayer { Slot, Kind (Paint / Volumes), Visible, Locked }`。**既定から外れた行だけ**持つ疎なリスト)。
  Vector2 の属性は 2 スロットに同じ値を書く。
- **順序は固定**: 手描きは絶対値(マスクなし)なので上に置くと下を全部塗りつぶす = 並べ替えに意味が無い。フィルタ / Autopaint を足すときは
  「生成物」の行として土台の上に並べる(ここで初めて並べ替えが意味を持つ)。
- 非表示 = cook / ライブ差分の合成に入れない(`TerrainCookHost` が `AttributeLayers` を読む: 手描きを読まない / ボリュームを塗らない。
  ライブ差分は行の表示が変わったスロットも送る)。手描きの非表示 / ロック = 塗れない: ブラシの CanWrite と文言(`塗る: X(手描きがロック中・塗れません)`)・
  `TerrainPaintContribution` のストローク開始・`terrain.paint` op が同じ規則(`TerrainLayerStacks.PaintBlockReason`)。

**マテリアルのスタック**(塗りモードの「マテリアル」節。既定で閉じる。ブラシでは塗れない):
- 行 = 編集層(高さのレイヤー一覧と同じ順・同じ層)→ 最後に **取り込み ID マップ**(`MaterialIdFile`)。
- 目 = **マテリアルだけ**外す(`TerrainEditLayer.MaterialVisible`。cook は weightAlpha = 0 として合成 = 高さはそのまま。層全体を消すのは層の Visible)。
  土台の目 = `TerrainAsset.MaterialBaseVisible`(false = 取り込み無しと同じ = 全 0 から)。錠と順序は層そのもの(形の一覧と共通 = UE と同じ単位)。
- 状態の文言: レイヤー非表示 / マテリアルなし(その層が ID を持たない)/ 重み 0 / 未取り込み(全 0)。

**配線**: 行の組み立てと操作 = `ZenEditor.Terrain/TerrainLayerStacks`(純関数。`BuildAttributeStack` / `BuildMaterialStack` / `Toggle` → Undo / Redo)。
`TerrainEditContribution.PublishLayers` が `TerrainToolState.PublishStacks` で配り、パネル(`TerrainStackRowViewModel`・共有テンプレート
`TerrainStackRowTemplate`)は読むだけ。目 / 錠 = `TerrainToolState.RequestStackToggle(key)` → Undo 1 段・dirty・ライブ cook(指紋: `AttributeLayers` /
`MaterialBaseVisible` / 層の `MaterialVisible`)。

**テスト**: ZenEditor.Tests `TerrainLayerStacksTests`(疎・Vector2 の 2 スロット・Undo・行の並びと状態・マテリアルの目は高さに効かない・保存の往復)、
`TerrainCookToolTests.Cook_AttributeAndMaterialStacks_HiddenRowsDropOut`(実 cook: 手描きの非表示 → ボリュームだけ・ボリュームの非表示 → 手描きだけ・
取り込み ID と層のマテリアルの非表示 → 0・高さは残る)、UITests `View_PaintMode_ShowsAttributeStackRows_WithSameRowParts`。
**残**: 実機の目視(ZenEditor.App が別作業のビルド破損で起動できない時点で実装)・フィルタ / Autopaint の行・手描きを複数枚(UE の層ごとの重み)にするか・
マテリアルのブラシ。

### 13.4 残(次の段)
1. **川の水面**: 実装済(2026-09-27・**Docs/Design/River.md** が真実)= `RiverFeature`(スプラインの帯メッシュ = `TerrainSplineComponent` River + `SplineComponent` + 地形の物理高さ)を水パスの Water packet として描き、海と同じ `ShadeWater` に川専用の表面(流向 2 位相の手続きさざ波・岸/急流の泡・流向の異方性 GGX)を差し込む。流れと泡は LBM-SWE + 格子泡の焼き込み(River.md §7。2026-09-29)。残(River.md §6)= SLW マテリアルの差し込み・Flow 属性(§13.11)を焼きの入力に・DistanceWater の泡・しぶき。
2. **Water_Flow 層**(流向 RG8 = WorldData の新スロット。今は 16 スロット固定)→ 水シェーダ / 配置(流れの向きへ倒す草)。
3. WorldData ペイントブラシは v0 実装済(§13.5)。属性の名前と型は §13.11、ブラシの形/フォールオフ/蓄積上限/塗り方は §13.13 で実装済(ヒートマップは §13.7)。
4. スプライン沿い配置(viability の `ParentDistance` 相当に「スプラインからの距離」= DistanceRoad / DistanceWater で今も「道端」「岸辺」は書ける)。道路メッシュ・クリックで描く・幅のハンドルは §13.14 で実装済(点ごとの幅とパネルからの追加は §13.8)。
