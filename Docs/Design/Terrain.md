# Terrain(Landscape)設計 — MVP(M1)

真実(実装済みの契約)。調査と選定理由は `TerrainResearch.md`(§5 の「手続き頂点」案は本書の「GPU 生成 16B 頂点バッファ」に置換済み)。

## 1. 固定仕様
- セクタ = **128m / 257×257 サンプル / 0.5m**(頂点=テクセル、境界サンプルは隣と共有)。
- quadtree 5 段: LOD0 128m … LOD4 2km。LOD1..4 は cook 時に子 4 個から **2:1 間引き**(親 (i,j) = 子 (2i,2j))で生成。
- 高さ: source = float(EXR R / `.r16` u16)。cooked = **R16_UNORM** + 全ノード共通 `heightOffset/heightScale`(全体 min/max)。
- マテリアル ID: R8 無圧縮 257²(任意。無ければ層 0)。層 ≤4(albedo/normal/ARM Guid + tiling + height-blend sharpness)。
- 物理: LOD0 全セクタの float32 を連結した bulk → Jolt `HeightFieldShape`(セクタ = 1 Static Body、穴 = FLT_MAX)。

## 2. データ(AssetSystemV2)
| 層 | 場所 | 内容 |
|---|---|---|
| C# source | `Editor/ZenEditor.Terrain/TerrainAsset.cs`('TRRN') | 高さ元ファイル bulk `SourceFile`(EXR/PNG16/.r16)、MaterialID PNG bulk `MaterialIdFile`、SourceFormat/Width/Height、SectorsX/Z(0=自動)、HeightScale/Offset、OriginX/Y/Z、Layers[]、**EditLayers[] + 並列 bulk(`EditLayerHeightDeltas/MaterialIds/MaterialWeights`。ProceduralLandscape.md §3)**。bulk は宣言パスの ordinal 順に並ぶ = cooker は `bulkNames` で名前解決(位置仮定は旧ファイルのフォールバック) |
| 作成/取り込み | `TerrainFactory`(New Asset → Terrain)+ `TerrainSourceImport`(エディタ「Import Heightmap…」= `App/AssetEditors/TerrainAssetEditor` と CLI `zen terrain.import-heightmap` が共有) | **ファイルドロップ importer は持たない**(UE Landscape 同型: 地形を作ってからハイトマップを指定)。C# はマジック判定と PNG IHDR 寸法のみ、デコードは native |
| cooker | `TerrainCooker.cs` → `Tools/TerrainCooker`(`Zen-TerrainCooker.exe`) | payload(ZTFS。**既定値省略** = C# 既定と一致させる)+bulk → `TerrainProduct`。EXR=`ImageExr`、PNG=`ZnImage/HeightmapDecode.h DecodePngGray16`(8bit は ×257) |
| product | `TerrainCook/Public/ZnTerrainCook/TerrainProduct.h` | `TerrainProduct{origin, spacing, heightOffset/Scale, sectors, lodCount, nodes[], layers[], physicsChunk, rootCount}` / `TerrainNodeRecord{lod, gridX/Z, min/maxHeight, heightChunk, materialChunk, childBase, slopeChunk, curvatureChunk}`(slope/curvature = WorldData 派生層 u8 257²。`WorldDataBuild.h`。2026-09-15 L0) |
| 純関数 | `TerrainBuild.h/.cpp` | Decode / Slice / Downsample / Quantize / BuildTerrainNodes(テスト: `TerrainCookTests`) |
| WorldData | `WorldDataBuild.h/.cpp` | Slope(度/90×255)/ Curvature(2 次差分/spacing、128 中心)の全体計算・差分更新(ハロ 1)・ノードへのスライス/2:1 間引き。全体場で計算してからスライス = セクタ境界一致。cooker が全ノードに bulk を積む(bulk 数 = ノード×3 + 物理) |
| runtime | `Engine/Assets/ResTerrain.h` | product を view として保持。ノード bulk は遅延読み(`ReadNodeHeights` / `ReadNodeWorldData`)、物理高さは初回常駐。CPU サンプラ = `Engine/Terrain/TerrainWorldData.h`(GPU `ZnShaders.Terrain.WorldData` と同じノード探索・双一次) |
| component | `Engine/Components/TerrainComponent.h` | `_terrain`(TResourcePtr)/`_collisionEnabled`/`_lodDistanceScale`。エディタの Add Component に自動列挙 |

`childBase` 規約: 子 (2x+dx, 2z+dz) = `childBase + dz*gridW(lod-1) + dx`(gridW(l) = ceil(sectorsX / 2^l))。`ResTerrain::ChildIndex` に閉じる。

## 3. 描画(Renderer)
**ノード = 通常の meshlet インスタンス**。既存の cull / VisBuffer ラスタ / resolve / CSM / picking を無改造で流用する。
- `MeshInstance::vertexBufferOverrideSrv` + `overrideBounds`(`MeshFeature::SetVertexBufferOverride`): 非スキンの頂点差し替え(flags 不変)。`MeshletScene` が record の vertexBufferSrv と球を差し替える。
  レガシー補助パス(selection/wireframe/velocity、`r.VisBuffer 0` の G-Buffer/shadow)も override 頂点を読む(`MeshFeature::CollectDrawPackets`。2026-08-30 Ocean M0 で追加。共有トポロジの index buffer は実データなので正しい格子が描かれ、外見は Default マテリアル)。
- `TerrainRenderResource`(`RenderTerrainSystem` が Guid+世代キーで所有・全シーン共有): ノード別 R16/R8 テクスチャ(全ノード常駐。WorldData Slope/Curvature の R8 も同居)、**WorldData テーブル**(ノード数 × `TerrainWorldDataRowGpu` 16B = {height, slope, curvature, materialId} SRV。`WorldData()` = `TerrainWorldDataGpu` 48B。ノード index は採番規約から算術で引く)、層テーブル(raw SRV)、ノード別 32B パラメータブロック(`TerrainNodeParamsGpu` を `MaterialSystem::RegisterBlock`)、**LOD 段ごとの共有トポロジ mesh**(`Private/Resources/GridTopology.h` `BuildGridTopology`。Ocean と共有。32×32 パッチ × 9×9 頂点 = 1024 meshlet × 81v/128t、`lodCount=1`・cullInfo なし=v2 経路が全 meshlet を予約、cone=127 で無効、meshlet 球は xz 正確・y は地形の全高範囲)。quad の対角は (x,z)→(x+1,z+1) で、Jolt `HeightFieldShape` の分割と同じ(`PhysicsWorldTest.HeightFieldQuadDiagonalMatchesRenderGrid` が鞍型 quad のレイキャストで固定)。描画と物理の面が quad 内で一致する。
- `TerrainFeature`(SkinningFeature 同型): CPU quadtree cut(距離 < ノード辺長 × lodDistanceScale で分割、4 子 resident、ノード予算 `kMaxActiveNodes=96`)→ 隣接 LOD 差 ≤1 を粗い側の追加分割で収束 → cut 差分を `MeshFeature::AcquireMesh/ReleaseMesh` で反映。cut は純関数 `ZnRenderer/TerrainCut.h`(`ComputeTerrainCut` / `ComputeTerrainEdgeLodDelta`。RendererTests `TerrainCut.*` が被覆・予算・LOD 差・非 2 冪セクタ数を固定)。**併合ヒステリシス** `kMergeHysteresis=1.1`: 直前 cut で分割済みのノードは 距離 < 辺長 × scale × 1.1 まで分割を維持(境界往復での毎フレーム再生成を防ぐ。判定は「自分も祖先も直前 cut に無い」= 孫まで割れていても分割済み)。
  **ジオモーフ**(`ZnRenderer/TerrainMorph.h` = CPU 参照実装、`TerrainVertexGen.slang` が同じ規則を GPU で評価): 頂点は LOD 段 k(0 = 自分、1 = 親…)の格子の「奇数点」で、段 k+1 の隣接 2 点(x / z / 対角 (x-s,z-s)→(x+s,z+s) = トポロジと Jolt の対角)の**表示高さ**の平均へ m_k = saturate((d − 0.6·E_k)/(0.4·E_k))(E_k = 2 × 段 k の分割距離 = 併合距離)で寄る。段 k+1 の点も同じ規則で再帰的に決まる(親も祖父へ寄っている = 連鎖)ので「子が m=1 で見せる形 = 親が今見せている形」が厳密に成り立ち、分割/併合のどちらでも形が飛ばない。隣が 1 段粗い辺の段 0 の奇数点は m_0 = 1(従来の吸着)。規則は位置とカメラだけの関数なので、同 LOD / 1 段粗い隣ノードの共有点で値が一致する(亀裂なし。RendererTests `TerrainMorph.*` が固定)。法線は「表示中の面の法線」: 段 k の点は偶奇を問わず自段の中央差分法線を (1−m_k)、段 k+1 の法線評価を m_k で合成(偶数点は高さだけ委ね、法線は混ぜる。m=0 の近景で偶数点だけ粗い法線になる縞を防ぐ)。CS の再生成はノード AABB で段ごとの m が 0/1 に確定しないノード(混在)だけ毎フレーム、確定ノードは状態変化時のみ(`TerrainActiveNode::morphSignature`)。ノード VB(32B ヘッダ + 82,944×16B ≈ 1.33MB)はプールから貸与。ヘッダ(bias/step)は `ComputeMeshVertexQuantization(ノード AABB)` で CPU が書く。
- `Passes/TerrainVertexGen.slang`(CS、group=パッチ、81 スレッド): 表示高さ+法線 = ジオモーフ木の評価(`EvaluateDisplayed`。辺吸着は m_0=1 として同じ木に含まれる。同 LOD の隣ノードのテクスチャも読んで境界の法線を両側差分にする)→ 接線(+X 射影、handedness −1 = bitangent は +Z)→ `EncodeOctNormalSnorm16/EncodeTangentFrame`(`MeshVertex.slang` に追加。C++ `MeshVertexPack.h` と対称)→ 16B パック。
- `Passes/TerrainResolve.slang`(PS、1 バケット): `VisBufferResolvePixelStage<TerrainMaterial>`。`paramOffset` → `TerrainNodeParams`(matId SRV / 層テーブル SRV / ノード原点・サイズ / **地表テーブル SRV + 行 index + ガター uv 係数**)→ 行(`TerrainSurfaceRowGpu`)の 3 面(合成 Albedo / Normal RG8 / Surface)を `sampleBindless2DGrad`(uvT = uv0·512/514 + 1/514、勾配 = `ctx.uv0Ddx/Ddy`·512/514)で読むだけ(TerrainSurfaceComposite.md §4.1。層ブレンドは合成 CS が事前評価。2026-09-06 A2)。合成の接空間法線は T = +X、B = +Z を幾何法線に射影した基底で摂動する。行無効 = エラー色。
- パイプライン接続: `RenderPipeline::CollectDrawLists` で Skinning の直後・`meshletScene->Update` の前に `UpdateLod` → `AddPasses`(フレームグローバル契約: 最初の view だけ)。
- RT: `RayTracingScene` は override インスタンスをスキップ(共有トポロジのダミー VB に BLAS が集約される誤描画防止)。per-node BLAS は M4。

## 4. 結線
- `RenderSceneBinder::SyncTerrain`(`Kind::Terrain`): `ResTerrain` 解決 → `RenderResourceBridge::ResolveTerrain`(全ノード bulk を読んで `TerrainRenderView` を詰め、層テクスチャを bindless 化)→ `TerrainFeature::Acquire`。pickingId は entity 単位(全ノード同 ID)。選択アウトラインはノード instance へ伝播。
- `WorldPhysicsAttachment::TryBindTerrain`(collider 無しの entity で StaticMesh より先): `PhysicsHeights()` をセクタ単位に `PhysicsShapeType::HeightField` Body 化(`_terrainBodies`)。

## 5. 制限(MVP)と次
- 全ノードのテクスチャを常駐(2km 地形で ~45MB)。ストリーミングは M4。
- entity transform は平行移動のみ(回転/スケール無視)。
- シャドウはメインカメラの cut を描く。RT 非対応。VT 無し(近傍 4 サンプル直接合成)。
- EXR は寸法を C# で読まない(cook が決める)。
- `r.VisBuffer` は既定 1(2026-09-06 変更)。0(レガシー G-Buffer)では地形は Default マテリアル外見(黒)になる。
- 未対応(AAA 差分・2026-09-05 時点): LOD 選択のフラスタム考慮/スクリーン誤差基準、ストリーミング(全ノード常駐)、地形の RT(BLAS)、層のアンチタイリング(マクロバリエーション/遠景焼き込み)、層数可変。
- 進化計画(WorldData 派生層/ペイント層+ブラシ IPC/編集レイヤー/侵食/配置グラフ)= **`ProceduralLandscape.md`**(L0〜L7。M2 ブラシは L1 に吸収)。**L0 実装済(2026-09-15)**: Slope/Curvature の cook・product・GPU 常駐・共通サンプラ(Slang/CPU)・植生散布の接地を WorldData 直読みへ置換(R32F 焼き廃止)。**L1-a/b/c 実装済(同日)**: 編集レイヤー(`TerrainAsset.EditLayers` + 並列 bulk)と cook 合成、`TerrainEditSession`(GPU 合成 → WorldData → 祖先間引き → ノード dirty。cook とバイト一致)、ブラシ(`TerrainBrushSubsystem` + `TerrainBrushToolMsg`。ビューポートの LMB ドラッグ → Paint 層 → 差分をエディタへ書き戻し + 物理 Body 再生成)。量子化の丸めは「+0.5 切り捨て」・傾斜は勾配²しきい値表に統一(GPU 一致のため。既存 cooked は再 cook)。
- 次(ビジュアル先行): **地表合成(疎でない VT)= `TerrainSurfaceComposite.md`**(段階 A0〜A5・第一ゲートは基準画像 FLIP 一致)。その後 M2 = IPC ブラシ編集(`PlacementRayFromUv` → ハイトフィールド交点 → 層テクスチャ更新 → dirty ノード再生成)。

- 道・川・木(2026-09-27・ProceduralLandscape.md §13): `TerrainSplineComponent`(Entity のスプライン → `TerrainAsset.Splines` の生成物 → 種類別 Splines 層・LayerId 束縛)と WorldData ペイントブラシ(スタンプをエディタへ返して CPU で塗り、`TerrainRenderResource::UploadWorldDataLayer` で表示へ写す)。
- 穴と表面変位(2026-09-15・ProceduralLandscape.md §9 L7): MaterialID 255 = 穴。cooker が物理高さを FLT_MAX にし、頂点生成(`TerrainVertexGen.slang`)が穴の頂点をパッチ内で主対角線上の穴の連なりの先頭へ畳む(3 頂点とも穴の三角形は面積 0)。表面変位バッファ = `TerrainFeature::SetSurfaceDisplacement`(窓内の頂点高さへ差分をバイリニア加算・`r.Terrain.Displacement`)。侵食 GPU ベイク = `TerrainErosionBake`(ProceduralLandscape.md 参照)。

## 6. 検証
- `Zen-TerrainCookTests.exe`(スライス境界共有 / 間引きの親格子一致 / ノード構築の決定性 / 量子化 / R16 デコード / product round-trip)。
- `Zen-PhysicsTests.exe --gtest_filter=PhysicsWorldTest.DynamicSphereRestsOnHeightField`。
- **解析ハイトマップ回帰**(plane/slope/sine/pyramid/saddle/step 513² を式から生成 = `ZenTesting/AnalyticHeightmaps.h`。r16 = round(h × 65535)、正解 = サンプル / 65535 × 100。2026-09-30 まで使っていた Blender 出力の r16/OBJ と一致を確認済み): `TerrainAnalytic.CookNodesMatchAnalyticReference`(cook 純関数 vs 正解 = 0.008mm)/ `PhysicsTerrainAnalytic.HeightFieldRaycastMatchesAnalyticReference`(Jolt レイキャスト vs 正解 三角形補間。Jolt は既定 8bit/サンプルのブロック圧縮なので誤差 ≤ ブロック内レンジ/255。0.5m 間隔の sine で最大 8.7mm)/ `TerrainFeatureGpuTest.*`(実 GPU で頂点生成 CS → 読み戻し。近景 m=0 で位置 = OBJ ±2mm(量子化格子 2^-8 の半分)・法線 = 中央差分 ±0.0006rad。モーフ帯で CPU 参照 TerrainMorph.h と一致)。
- **基準画像**: `Docs/Baselines/Terrain/`(`manifest.json` にレベル・光源・CVar・固定カメラ 5 か所の pose。`capture.ps1 [-OutDir]` で撮影、`flip_compare.py <dir>` で比較)。Lit / Normal / Wireframe × 5 視点。**2026-09-06 A2(地表合成読み)で再凍結・撮影は manual 露出(`r.AutoExposure 0`)**。旧基準は `history/2026-09-06_pre_a2/`。ゲート = 全体 FLIP 平均 < 0.02 かつ地形内部 p99 < 0.2(再撮影ノイズ床 = 平均 ≤ 0.0011 / p99 ≤ 0.024)。最適化を入れた後は同条件で撮り直して比較する(ビジュアル固定方針)。
- エディタ: Content Browser「New Asset → Terrain」→ ダブルクリックでタブ → 「Import Heightmap…」(.exr/.png/.r16)→ 保存 → Add Component `TerrainComponent` → `_terrain` にアセットをセット → ビューポートで LOD 段切替(wireframe)。CLI: `zen terrain.import-heightmap <asset> <file> [--material-ids <png>]`。
