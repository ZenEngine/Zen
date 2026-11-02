# メッシュレットの多材質クラスタ(三角形を材質順に並べた範囲表)— 段階 3 の設計

状態: **3a を実装(2026-10-31。全体 DAG・粗い段だけ多材質・LOD0 はサブメッシュごと)。c01 の A/B で GPU +1.1%・画質わずかに悪化
(§9.1)。ユーザー決定「器を先に、簡約器はその中」で既定のまま残し、差は器の中で詰める。** 実装の記録と設計からの差は §9。以下の本文は設計時(2026-10-12)のまま。
元の状態: 設計(2026-10-12。未実装・未計測)。`MeshletBoundaryPricing.md` の段階 1(継ぎ目の値段づけ = Protect 全段外し + D2')は別ワークフローが実装中で、
本書はその上に載せる。同書の**段階 2(親クラスタを材質で分けて 1 材質クラスタを保つ D6〜D8'')は廃止**し、付録 A(段階 3)を本書で直接設計する。
D7 の「材質を頂点で運ぶ局所 one-hot + 多数決」は、簡約後の三角形に材質を付ける機構として**残す**(多材質クラスタでも必要)。
ユーザー決定(2026-10-12): 「まず Nanite と同じ速度にすることが目的。公開資料 [K21] にあった方法で実装する」= クラスタは複数材質を持ち、三角形を材質順に
並べた範囲表(Material Table)を持つ。固定するのはグループ境界の辺だけ。誤差は位置と属性の QEM。DAG は 1 つの根。
同日のユーザー許可: 三角形 → slot の解決関数は `MeshletGpuScene.slang`(未コミット変更あり)に置いてよい(「混ざっちゃってもいいよ」)。

行番号は 2026-10-12 に読んだ時点のもの。`BuildMeshlets.cpp`(2,621 行・段階 1 実装入り)/ `RenderMesh.h` / `MeshletCookTest.cpp` は別ワークフローが編集中なので
実装時にはずれる。本書は他の設計書を書き換えない(実装時に書き換える文を §2.4 に示す)。コードは変更していない。
レビュー反映(Codex 設計レビュー 1 巡目、2026-10-12。`Saved/CodexReview/meshlet-multimaterial-clusters-design/`): 影ビンの所属リストの容量(R7)、同一性の引きと最適化の順(K5 / K6)、
ページとスキンの読み手の検査(F4 を 3 か所に)、旧 cooked の互換の範囲(F1)、T1 / T2 の正解の取り方、リゾルブの追加ロードの見積り(R9)。執筆者側で足したもの: 全 SW モードでの
SW ラスタの Masked の扱い(R5)。2 巡目: 影ビンの超過の通知を `stats.Meshlet` から独立(常時オンの読み戻し)・超過語を毎回書く(R7 / T14b)、旧 cooked の slot の範囲は
cooked 監査で確定(F1 / §7)、追加ロードの見積りを §2.1 / §6 と揃えた(+2)。

引用(論文・公開講演のみ。製品のソースは読まない・引用しない):
- [K21] B. Karis, "A Deep Dive into Nanite Virtualized Geometry", SIGGRAPH 2021 Advances in Real-Time Rendering(公開 PDF)。p.31-48 固定はグループ境界だけ、
  p.55 位置と属性の QEM、p.95 根は 1 クラスタ、p.136 Material Tables の要旨: 「クラスタを 1 材質に限定して別メッシュとして扱うこともできたが、簡約に対して
  制約が強すぎ、ビルドのひび割れの扱いも非常に複雑。三角形ごとの材質をクラスタに持たせるのが最善。三角形を材質順に並べ、材質ごとの範囲を保存。多くのクラスタは
  3 材質以下で表は 32 bit に収まる。3 を超えるときは最大 64 材質の可変表へ間接参照」(記憶ベースの要約。ビット配分の再確認は実装時 = §7)。
- [W24] G. Wihlidal, "Nanite GPU Driven Materials", GDC 2024(ラスタのビン。`ShadowOpaqueBins.md` §1 が既に引く)。
- meshoptimizer 1.3(MIT。`Engine/Thirdparty/meshoptimizer`)。`meshopt_buildMeshlets*` は {局所頂点 → 入力 index, 三角形 → 局所頂点 3 つ} だけを返し、
  出力三角形 → 入力三角形の対応は返さない(`meshoptimizer.h` :700-716 / :731 / :748 / :761)。`attribute_count ≤ 32`(:535)。

## 0. 目的・ユーザー決定・採否の条件

- **目的**: 粗い段で簡約を止めている固定(継ぎ目 = 段階 1 で外す、サブメッシュ境界 = 本書)を無くし、DAG がメッシュ全体で 1 本の根まで縮むようにする。
  サブメッシュ境界を「クラスタは 1 材質」の制約ごと外す = 粗い段のクラスタは材質をまたぎ、三角形ごとの材質を範囲表で持つ。
- **採否の条件**(`MeshletBoundaryPricing.md` §0 と同じ): **同等画質(参照 T = 0.125 との差分画素が床の範囲)で、c01 の交互 A/B の GPU 壁時計の中央値が悪化しない。**
  三角形数・クラスタ数・根の数は目安であって条件ではない。RenderCheck の Golden が変わるなら差分画像を添えてユーザー承認。しきい値や許可した警告は緩めない。
- **やること**: cook 形式(範囲表)、cook(全体 DAG・材質の運び・材質順ソート・範囲表・代用形状・診断)、ランタイム(解決関数・ラスタ・影ビン・リゾルブ・デバッグ)、
  テスト、全メッシュ + 全マテリアルの再 cook、計測。
- **やらないこと**(§6): 段階 2 の D8(親を材質で分ける)、LOD0 の多材質化(3b は実験としてだけ)、Masked の SW ラスタ分担、ヘッダ 48 B 化、集合体・QEM opt-in への適用。

## 1. 現状(クラスタ = 1 材質の前提がある箇所)

### 1.1 記録と GPU レイアウト・再 cook の規則(事実)

| 記録 | 場所 | 契約 | 材質の欄 |
|---|---|---|---|
| `StaticMeshMeshlet` | `RenderMesh.h` :105-115 | 32 B。「GPU セクションへ memcpy 1:1。フィールド追加はレイアウト契約の変更」(:114)、`static_assert(sizeof == 32)`(:115)。`counts = vertexCount \| triCount<<8 \| materialSlot<<16`(:112) | **あり**(16 bit)。cook は `std::min(materialSlot, 0xFFFF)` で**黙って飽和**(`BuildMeshlets.cpp` :237-238) |
| `MeshletCullInfo` | :245-255 | 48 B 並列。`_pad0/_pad1` = ページ番号(`BuildMeshStreamingLayout.cpp` :369-374)。DAG 無しのメッシュ(`GridTopology.cpp` :31-41)は持たない | なし |
| `MeshStreamingPage` / `MeshStreamingRootLayout` | :355-367 / :370-380(Product・Field 1..10 / 1..7) | ページは `[頂点参照][三角形 u32 × triangleCount][頂点]`、根ブロックは `[頂点ヘッダ 32][ヘッダ 32B×N][LOD 表][cullInfo][ストリーミングヘッダ 16][根のクラスタデータ][根の頂点]`(`BuildMeshStreamingLayout.cpp` :323-394)。**ヘッダと cullInfo は全クラスタ分が根に常駐**(`MeshStreaming.md` :218-219) | なし |
| `streamingFallbackRanges` | :456(`MeshStreamingView.fallbackRanges`)、product Field 41 | 代用形状の submesh 範囲。「product の subMeshes と同じ番号・並び(空の submesh もある)」(`MeshStreaming.md` :360)、`fallbackRanges.size() == subMeshes.size()`(`RenderMesh.cpp` :1379) | `materialSlot`(submesh 単位) |
| `meshletSubMesh` | :413-414(cook 専用・書き出さない) | クラスタ → サブメッシュ番号。消費者 = `BuildMeshStreamingLayout.cpp` :141-146(整合検査)/ :431(代用形状)だけ | クラスタ単位 |
| `MeshProduct` / `mesh_bulk` | :513-535(`kCount` 15) | bulk 行 = meshlets 2 / meshletVertices 3 / meshletTriangles 4 / cullInfo 5 … hierarchy 14 | — |
| メッシュレコード 80 B | `MeshletScene.h` :42-60、`MeshletGpuScene.slang` :114-118 | byte 72 = `hierarchyOffsetBytes`(共有ローダは読まず `MeshletCull.slang` :1334-1339 が生読み)、byte 76 = `reserved` | — |
| 可視リスト・payload | `MeshletCull.slang` :927-928、`VisBufferRaster.slang` :156、`VisBufferRasterMask.slang` :46 | `{instanceIndex, meshletIndex}`・`((slot << 7) \| triangleIndex) + 1`(三角形番号 7 bit = 0..127)。凍結契約 | — |

- GPU の並び(非ページ化 `StaticMeshRenderResource.cpp` :171-232): `[meshlets][lods][meshletVertices][meshletTriangles][cullInfo][ストリーミングヘッダ 16][階層の木]` を 1 本の raw バッファに連結。
  ページ化(:296-311)は根ブロックの位置 − 32 をレコードに持ち、ヘッダの `vertexOffset / triangleOffset` はメッシュレット SRV からの絶対位置(ページ導入時に
  `PatchMeshStreamingPageForSlot` :463-491 が足す)。
- 三角形の読み(`MeshletGpuScene.slang` :282-290 `LoadMeshletTriangle`): `trianglesOffsetBytes + (header.z + triangleIndex) * 4`。
- **再 cook の規則**(確認済み):

| 変えるもの | 再 cook されるもの | 根拠 |
|---|---|---|
| `Engine/Sources/MeshCook/**`(cook ツール) | **全メッシュ**(static / skinned) | `StaticMeshCooker.cs` :22、`SkinnedMeshAssets.cs` :142 = `EngineTools.ToolSourceStamp("Zen-MeshCookHost.dll")` |
| `MeshProduct` / `MeshStreamingRootLayout` の欄(ZNPROPERTY) | 旧 cooked は Open 失敗 → 再 cook(元ソースからの再 import の文 :577) | `ProductTraits<MeshProduct>::kVersion`(`MeshCook.products.generated.h` :79-81。HeaderTool 生成)= FNV-1a(完全名 + 各欄の id:name:type:offset + size。`Engine/Tools/ZenHeaderTool/ProductLayout.cs` :209-236。確認済み)。**本設計は欄を足さない**(§2.1)ので版は**変わらない**(bulk の `counts` の意味変更は版に入らない = 旧 cooked の識別は F4 の検査が担う) |
| `Engine/Shaders/Private/ZnShaders/**/*.slang` | **全マテリアル**(+MaterialInstance。cook 済み resolve DXIL / マスク PS を焼き直す) | `MaterialCooker.cs` :95-131 = `ZnShaders/` 配下の全 `.slang` の内容ハッシュ + コンパイラ + アセンブリ。`Passes/` は対象外(:103) |
| `Passes/*.slang` | 再 cook なし(エンジンのシェーダ再ビルドだけ) | 同上 |

  `MeshletGpuScene.slang`(解決関数を足す)と `VisBufferResolveQuad.slang`(画素の三角形で slot を引く)は `ZnShaders/` なので、**全マテリアル再 cook は避けられない**。

### 1.2 前提のある箇所(全列挙)

凡例: **変** = 多材質で誤る(本書で変える)/ **不変** = 材質を読まない、またはサブメッシュ単位で正しい。

**シェーダ(変 15)**

| # | ファイル:行 | 前提 | 変更(§2.3) |
|---|---|---|---|
| S1 | `ZnShaders/Scene/MeshletGpuScene.slang` :218-221 `MeshletMaterialSlot(header)`、:247-251 `LoadMeshletSlotRecord`、:258-279 `MeshletSlotHasBucketFlag / IsMasked / IsTwoSided`(header → 1 slot) | クラスタ 1 slot | R1 解決関数を足し、header → slot の 3 関数は呼び手を全部差し替えて削る |
| S2 | `Passes/VisBufferRaster.slang` 不透明 MS :107-127(`skipMasked` :116 / `twoSided` :120 をクラスタ単位で決め `SetMeshOutputCounts` :127 は 1 回)、:147-159(スレッド = 三角形番号) | クラスタ単位の採否 | R3 範囲単位 |
| S3 | 同 Masked MS :249-261(スロットレコード :254-255 でバケット一致をクラスタ単位、`SetMeshOutputCounts` :261)、:288-299(`paramOffsetBytes = slotRecord.x` :294 をクラスタ一様に per-primitive へ) | 同上 | R4 範囲ごと。`VisBufferMaskPrimitive`(`VisBufferRasterMask.slang` :33-42)は per-primitive なので契約不変 |
| S4 | `Passes/VisBufferSwRaster.slang` :205-213(Masked は return :208-211、`twoSided` :213 クラスタ一様)、:249-290。**全 SW モード**(`r.VisBuffer.SwRaster 1` = `VisBufferSwRasterPass.cpp` :69-71 `useSlotClass = false`)ではカリングの分類が無く Masked のクラスタも SW に来る(SW は Masked を描かず、materialize 後に `VisBufferPass::AddMaskedPass` :359-370 が Masked バケットだけ追記 = `VisBufferPass.h` :84-87) | 同上 | R5 `twoSided` **と Masked** を三角形ごと(クラスタ単位で飛ばすと全 SW モードで混在クラスタの不透明の範囲が誰にも描かれない) |
| S5 | `Passes/MeshletCull.slang` :917-923(裏向きコーンでも TwoSided なら残す :919) | 同上 | R6 「いずれかの範囲」 |
| S6 | 同 :951-957(Masked は常に HW :952。SW/HW の分類はここで 1 回だけ) | 同上 | R6 「いずれかの範囲が Masked → クラスタごと HW」 |
| S7 | `Passes/MeshletShadowRaster.slang` 共有 MS :137-146(ビン無しの全体起動で `twoSided` :141 / `masked` :143、ビンの起動はスロット表を読まない :137)、:165-172 | 同上 | R7/R8 範囲単位(ビンは自分の範囲だけ) |
| S8 | 同 Masked 影 MS :216-222(スロットレコード :217)、:246-255(`paramOffsetBytes` :254) | 同上 | R8 S3 と同形 |
| S9 | `Passes/MeshletShadowBin.slang` :59-100 `ClassifyElement`(**1 要素 = ちょうど 1 ビン**。スロット :79)、:147-163 Classify(wave 集約 :113-128 は述語ごと・`opaque0 \|\| opaque1` で早期 return :158-161)、:185-215 Scatter | 1 要素 1 ビン | R7 多重所属 |
| S10 | `Passes/MeshletShadowSwRaster.slang` :191(`active = !masked`)/ :192(`twoSided` クラスタ一様)、:279-293。影の SW はハイブリッドだけ(`r.Shadow.Meshlet.SwRaster` = 「小さいクラスタだけ SW・Masked は HW」`PipelineCommon.cpp` :48-52)なので Masked はカリングが HW に倒す | 同上 | R5 と同形(Masked も三角形ごとに飛ばす = 主ビューと同じ形で、分類に頼らない) |
| S11 | `ZnShaders/Shading/VisBufferResolveQuad.slang` :39-50 `FetchResolveSlotRecordFrom`(payload → header → **クラスタの slot**。`payload & 0x7F` を捨てる) | 画素の材質 = クラスタの材質 | R9 三角形の slot。署名不変 |
| S12 | `ZnShaders/Shading/VisBufferResolve.slang` :110-113(cbuffer 版)、:323(リゾルブ本体)。`FetchTriangle` :115-132 は幾何だけ | 同上 | S11 で閉じる |
| S13 | `Passes/VisBufferResolveBin.slang` :141-143 `ClassifyPixel` | 同上 | S11 で閉じる |
| S14 | `Passes/DebugView.slang` :636-637(SW/HW 表示の masked)、:1028-1033(MaterialId / ShaderComplexity / TexelDensity の `slotRecord`)、:1112(TextureStreaming の `slotTableOffset + MeshletMaterialSlot(header)`)。:1227 は S2H 診断の手書き `* 32 + 16`(slot は読まない = 不変) | 同上 | R10 画素の三角形番号(:252-256 `vis.triangleIndex`)で引く |
| S15 | `Passes/MeshletStats.slang` :64-81(Masked のクラスタ数・三角形数 :67) | 同上 | R10 範囲ごとに Masked の三角形数 |
| 不変 | `MeshletVelocity.slang` :65-67、`MeshPicking.slang` :116-122、`SelectionMaskVisBuffer.slang` :50-57、`VisBufferSwMaterialize.slang`、`ImpostorResolve.slang`、階層カリング(`MeshletCull.slang` :1334-1339 ほか)、`IsPagedMesh` :187-190 | 材質を読まない | — |

**C++(変 6・不変)**

| # | ファイル:行 | 前提 | 変更 |
|---|---|---|---|
| C1 | `MeshCook/Public/ZnMeshCook/RenderMesh.h` :112(`counts` の説明)、:413-414(`meshletSubMesh`)、:141 / :151(`rootClusterCount` の理想 = サブメッシュ数)、:185(「材質の境界(段階 2)は将来ここに足す」)、:753(「meshlet はマテリアルスロットを跨がない」)、:360(`MeshStreamingPage.triangleCount`「三角形 u32 の数」) | 文と欄 | F1〜F3 の定義(定数・pack / unpack の純関数)、`meshletSubMesh` 廃止、文の書き換え(§2.4) |
| C2 | `MeshCook/Private/BuildMeshlets.cpp` :206-213 `WorkCluster`(材質欄なし)、:217-263 `EmitMeshlet`(slot 1 つ・飽和 :237-238)、:266-280 `ExtractIndices`、:323-394 `BuildAndEmit(…, materialSlot, …)`(:360-364 `kOptimizeClusters`)、:396-401 `BuildCrossSubmeshLock`、:1123-1129 `BuildDagLevel(…, materialSlot, …)`、:1552-1553 親を同じ slot で発行、:1442 `PruneFreeComponents`(index 列を in-place に詰める)、:1452 sloppy(位置だけの格子併合)、:1437 / :1499-1500 `DiscontinuityEdges`(種類は UV0 / 色 / UV1)、:2393-2408 Phase 1、:2419-2459 Phase 2(サブメッシュごとのループ :2443-2459、`BuildDagLevel` 呼び出し :2455)、:2370 / :2400 / :2458 `meshletSubMesh`、:2548 「完全収束 = サブメッシュ毎に 1 本」 | slot 1 つ・DAG はサブメッシュごと | K1〜K10 |
| C3 | `MeshCook/Private/BuildMeshStreamingLayout.cpp` :63-85 `ClusterSection::Add`(:81-84 は `triangleCount` 語だけコピー)、:141-146(`meshletSubMesh` 整合)、:420-456 代用形状(:431 `meshletSubMesh[oldIndex]` クラスタ単位・:439-447 は三角形ループ済み)、:493-532 `ValidateMeshStreamingPage`(:515-518 三角形範囲) | クラスタ → サブメッシュ・三角形区画 = 三角形だけ | F2 の表を区画と一緒に運ぶ・検査・三角形ごとの slot で代用形状 |
| C4 | `MeshCook/Private/RenderMesh.cpp` :1420-1481(ページ化のロード検査。:1444-1445 根の三角形範囲と :1457-1465 の語の検査・:1475-1476 は**ページのヘッダの範囲だけ**(本体はまだ無い)。**slot は検査しない**)、:1553-1556(非ページ化は bulk サイズだけ)、:786(`meshletTriangleCount` = 配列長)。ページの本体は実行時に取得して `ValidateMeshStreamingPage` で検査する(`Renderer/Private/Resources/MeshStreamer.cpp` :560-575。壊れたページは常駐にせず Error ログ = ロード失敗ではない)。**スキンメッシュの読み手は別実装で検査なし**(`MeshCook/Private/SkinnedMesh.cpp` :636-645 本体・:704-716 離散 LOD。アップロードは `SkinnedMeshRenderResource.cpp` :24 / :51 → `StaticMeshRenderResource::Create` = 非ページ化と同じ連結) | 範囲 = triCount | F4 の検査(表の不変条件・slot ≤ max(subMesh.materialSlot))を**3 か所**に: 非ページ化 + 根(`ReadMeshAsset*`)、スキン(本体 + 全離散 LOD)、ページ導入(`ValidateMeshStreamingPage` に maxSlot を足す) |
| C5 | `Tools/MeshCookHost/Private/MeshCookHostApi.cpp` :37-50 `RemapMaterialSlots`(コメント「meshlet はサブメッシュ単位で生成され counts に materialSlot を焼く」。検査するのは**変換前**の添字 < `slotMapCount` だけで、変換後の値 = `MergeSlots` の永続 slot に上限の検査は無い = F1) | 文 | 契約(remap は `BuildMeshlets` より前)は不変。文だけ直す。変換後の slot > 0xFEFF は `BuildMeshlets` が cook 失敗にする(K10) |
| C6 | `MeshCook/Private/ClusterPartition.cpp` :431 `maxPartitionSize = target + target/3`(= 10) | 段階 2 の「k ≤ 10」 | 段階 3 では k(グループの slot 数)に上限なし → K3 |
| C7 | `Renderer/Private/Shadow/MeshletShadowPass.cpp` :370-371 `binnedList` = `cull.capacity × 4 B`(= 可視リストと同じ要素数)。`MeshletShadowBin.slang` :174-182 Reserve は全ビンの件数を累積するだけ・:185-215 Scatter は容量を見ずに書く(今は「1 要素 = ちょうど 1 ビン」が Σ ≤ capacity を保証) | 延べ所属数 ≤ 可視数 | R7 多重所属で Σ が capacity を超えうる → 所属リストの容量を分け、超過をガード + 計数する |
| 不変 | `Renderer/Private/VisBuffer/MeshletScene.cpp` :65-73 `ComputeSlotCount` / :320-333(スロット表 = `max(subMesh.materialSlot)+1`。クラスタを読まない。`hasMasked` はインスタンス単位)、`MeshletScene.h` :58 `reserved`(本設計では**使わない**)、`Renderer/Private/Features/RayTracingScene.cpp` :203-209 / :243-262(BLAS = `SubMeshes()` ごと)/ :313-324(`ForceOpaque` はサブメッシュの slot)/ :343(ShadeEntry = サブメッシュごと)、`SkinningFeature.cpp` :467-468、`TextureStreamer.cpp` :647-700(`SubMeshes()` × `uvDensity` × `slotMaterials` :691-700)、`StaticMeshRenderResource.cpp`(区画の連結は不変 = 表は三角形区画の中)、`MeshStreamer.cpp`(ページ導入のパッチは `triangleOffset` を足すだけ = 表も一緒に動く)、`GridTopology.cpp` :40(slot 0 = 番兵なし)、`MeshletScene.h` :42-60(レコードは不変) | 材質はサブメッシュ単位 / 三角形区画の中身を知らない | — |

**テスト(変 6・不変)**

| # | ファイル:行 | 前提 |
|---|---|---|
| T1 | `RendererTests/Private/MeshletCookTest.cpp` :81-83 `SlotOf`(`counts >> 16`)、:266-296 `KeepsMaterialSlotPartition`(全クラスタ slot ∈ {0, 3}・元頂点が自 slot の LOD0 頂点集合の内側)、:662-685 `DagMetricsShowHealthyConvergenceOnDenseGrid`(「完全収束 = サブメッシュ数」)、:687-733 `DagKeepsSplitMaterialBorderWatertight`(説明文)、:2287-2293 `DagLevelDiagnosticsMatchCookOutput`(`lockedSubmeshBorder > 0` を 2 サブメッシュ格子で期待) | 1 slot・DAG はサブメッシュごと |
| T2 | `MeshletCookedAssetAuditTest.cpp` :188-203(`counts >> 16 ≤ maxSlot`)、:483-569 `DISABLED_SubmeshBoundaryShareOfRoots`(参考値)、:1073-1105(段の表の印字) | 1 slot |
| T3 | `FoliageMeshletTest.cpp` :130 `SlotOf` / :182(葉面積を slot で集計) | 集合体は 1 slot(従来経路のまま = 不変。ASSERT だけ足す) |
| T4 | `MeshVertexAttributesTest.cpp` :122(`counts & 0xFF` だけ) | **不変** |
| T5 | `MeshStreamingLayoutTest.cpp` :55-57(fixture は 2 サブメッシュ slot 0 / 3)、:251-304 `FallbackIsAValidCutOfTheDag`(`counts >> 8` の三角形数 × 3 = 代用形状の index 数 :271-274) | 代用形状の作り方(検査は三角形数で突き合わせ = 不変。「各サブメッシュの範囲は自 slot の三角形だけ」を足す) |
| T6 | `MeshletVisBufferTest.cpp` :67-119(fixture は全部 1 サブメッシュ slot 0 :81 / :114-115)。影響するテスト: :881 `MaskedRasterDiscardsMaskedTexels`、:946 `TwoSidedRastersBackFaces`、:1199 `SwRasterMatchesHwRaster`、:3235 `MeshletShadowCullKeepsBackfacingClusters`、:6279 `MeshletShadowMaskedDrawsByBucketOnly`、:6491 `ShadowOpaqueBinsMatchWholeListDispatch`、:6620 `MeshletShadowSwRasterMatchesHw`、:6939 `UnorderedSlotsMatchOrderedCullAsSets`、:8136 `ComputeResolveBinsMixedQuadsAcrossTiles` | GPU テストに多材質クラスタが 1 つも無い |
| T7 | `GridTopology.cpp` :40 | **不変** |

## 2. 決定

### 2.1 形式(F1〜F4)

**候補の比較**(三角形は最大 128 = `firstTri` 7 bit・`triCount` 8 bit。表を置く場所が論点):

| 案 | 置き場・符号化 | 変わるもの | 費用(多材質の画素 / クラスタ) | 評価 |
|---|---|---|---|---|
| **A(採用)三角形区画の末尾** | クラスタの三角形語の直後に範囲表 u32 × R を置く(`meshletTriangles[triangleOffset + triCount + r]`)。`counts` の slot 欄に「多材質 + 範囲数」の印 | cook の発行、`ClusterSection::Add`、ロード検査、シェーダ。**product の欄・根ブロックの区画・メッシュレコード・共有ローダ・`StaticMeshRenderResource` の連結・ページ導入のパッチは不変** | 多材質の画素 = +2 ロード(レコード +64 の `Load4` = `trianglesOffsetBytes` と、表の `Load4`。範囲 ≤ 4)、一般は +1 + ⌈R/4⌉。単一材質 = +0(レコードの読みを印の分岐の中に置く。R9) | 表はクラスタの三角形と同じ区画(同じページ)にあり、三角形を読める所なら必ず読める。スロットを読む所は全部「描くと決めたクラスタ」(`MeshletCull.slang` :853-856 の `return` の後 = 常駐)なので、表が根ブロックに無くても困る読み手は無い |
| B 別区画 + クラスタ並列の語 + レコード byte 76 | 速い経路 `{slot0:6 \| slot1:6 \| slot2:6 \| end0:7 \| end1:7}`(≤ 3 材質・slot < 63 = 32 bit)、脱出符号で可変表 `{slot:16 \| firstTri:8 \| triCount:8}` へ。非ページ化は木の後ろ、ページ化は根ブロック Field 8。レコード byte 76 = 表の offset、ローダ `Load2 → Load4` | product 欄 3(bulk 行 15・`kCount` 16)、`MeshStreamingRootLayout` Field 8、`MeshletMeshGpu.reserved`、`LoadMeshletInstance`、`StaticMeshRenderResource.cpp` :171-232 / :296-311、`ValidateMeshStreamingRootLayout`、`MeshCook.generated.cpp` の再生成(ユーザーの未コミット編集と衝突) | A と同じ(レコード byte 76 の読み + 速い経路の語 1 ロード = +2) | 利点 = 根ブロック常駐(非常駐クラスタの材質も読める)だが、それを使う読み手が今は無い。符号化が 2 種(速い / 遅い)でテストも 2 倍。[K21] の「32 bit に収める」を字義どおり形にした案だが、A はレコード + `Load4` 1 回で同じ費用。**退ける**(変更面が広く、利点を使わない) |
| C ヘッダ 48 B 化 | `StaticMeshMeshlet` に範囲表の先頭 3 件を持つ | `kMeshletStrideBytes = 32`(`MeshletGpuScene.slang` :26 / :209 / :215)、`sizeof == 32`(`RenderMesh.h` :115)、根ブロック `lodsOffset == headersEnd`(`BuildMeshStreamingLayout.cpp` :326 / :547)、`MeshStreamer.cpp` のヘッダ書き換え、`DebugView.slang` :1227 の手書き `* 32 + 16`、テスト(`MeshletCookTest.cpp` :477 / :2111、`MeshletCookedAssetAuditTest.cpp` :906、`SkinnedMeshCookTest.cpp` :161)、全クラスタ +16 B | +0 | **退ける**(読み手の範囲が最も広い) |
| D `MeshletCullInfo._pad0/_pad1` | — | — | — | ページ番号で使用済み(:369-374)、DAG 無しは cullInfo を持たない。**退ける** |

- **F1 ヘッダ(32 B 凍結)の slot 欄に印を入れる。** `counts` bits 16..31 = `slotField`:
  - `slotField < 0xFF00` → 従来どおり単一材質クラスタ(`slot = slotField`。記録と GPU の読み方は今と**バイト一致**)。
  - `slotField >= 0xFF00` → **多材質クラスタ**。`rangeCount = slotField & 0xFF`(2 ≤ rangeCount ≤ `kMeshletMaxMaterialRanges` = 64。[K21] の「最大 64 材質」と同じ数)。
  - 判定はバイト演算 1 つ(`(counts >> 24) == 0xFF`)。slot の上限は `kMeshletMaxMaterialSlot = 0xFEFF`。**slot がそれを超えたら cook 失敗**(今の `std::min(…, 0xFFFF)`
    :237-238 の黙った飽和は、印と衝突するので削る = fail-loud)。
  - **旧 cooked との互換は「全 slot < 0xFF00 の旧 cooked」に限る。** slot の出どころ: `RemapMaterialSlots`(`MeshCookHostApi.cpp` :37-48)は**変換前**の添字を `slotMapCount` で検査し、
    変換後の値は `MergeSlots`(`Editor/ZenEditor.Mesh/MeshSourceComposer.cs` :231-258)が作る**永続 slot**(既存の slot を保持し、新しい名前は末尾に足し、消えた名前も保持 =
    再 import で増えうる。上限は「そのメッシュで今までに見た材質名の数」)。構造からは「全実アセットが 0xFF00 未満」とは言えないので、**実アセットの範囲は未確認(§7)**として
    cooked 監査(§4.1)が全 cooked の `maxSlot < 0xFF00` を ASSERT して確定する(集合体 / GridTopology / プレビューは slot 0)。
    万一 slot ≥ 0xFF00 の旧 cooked を読んだら「範囲数 = 下位 8 bit」と解釈し、表の検査(F4。次のクラスタの三角形語は上位バイトが 0 = `triCount` 0 で必ず不変条件を破る。
    最後のクラスタなら区画の範囲外)で、非ページ化 / 根のクラスタは**ロード失敗**、ページのクラスタは**ヘッダの範囲検査で分かるなら初回ロードで拒否、表の中身で初めて分かるなら
    ページ導入の拒否**(F3 / F4-3)になる = 黙って読み違えない。
    product の欄を足さないので `ProductTraits<MeshProduct>::kVersion` は変わらない(`ProductLayout.cs` :209-236 = 欄の id:name:type:offset + size の FNV-1a。確認済み)=
    版では旧形式を識別できない(識別は F4 が担う)。どのみち cook ツールのソース変更で全メッシュが再 cook される。
- **F2 範囲表 = クラスタの三角形語の直後(同じ区画・同じページ)。** `meshletTriangles[triangleOffset + triCount + r]`(r ∈ [0, rangeCount))、
  `entry = slot(bits 0..15) | firstTri(bits 16..23) | triCount(bits 24..31)`(各 1 バイト境界。`firstTri` ≤ 127、`triCount` 1..128)。
  **不変条件**: slot は昇順で重複なし(1 クラスタで同じ slot は 1 範囲)、`firstTri[0] = 0`、`firstTri[r+1] = firstTri[r] + triCount[r]`、Σ `triCount` = ヘッダの triCount、
  全 slot ≤ `max(subMesh.materialSlot)`。クラスタの三角形はこの順(slot 昇順)に**並べ替えて**積む(頂点集合は変わらない)。
  GPU の読み = `trianglesOffsetBytes + (header.z + MeshletTriangleCount(header) + r) * 4`(`LoadMeshletTriangle` :285 と同じ式の延長。`ByteAddressBuffer.Load4` は 4 B 境界で足りる)。
  表の末尾を超える `Load4` の語は index のガードで使わない(raw buffer の範囲外読みは 0 を返す仕様。ページプールでは次のページの語 = 使わない)。
- **F3 ページ化メッシュ**: `ClusterSection::Add`(:81-84)は `triCount + rangeCount` 語をコピーし、`MeshStreamingPage.triangleCount`(Field 6)の意味を「三角形と範囲表の語数」に
  する(欄は不変)。`ValidateMeshStreamingPage` :515-518 と `RenderMesh.cpp` :1444-1445 / :1475-1476 の範囲検査は `triCount + rangeCount` に広げる(ヘッダだけで分かる不整合 =
  印の範囲数が区画の外・範囲数 > 64 は、ページのクラスタでも**初回ロードで拒否**される。:1475-1476 はヘッダとページの語数だけで判定できる)。表の**中身**の不変条件は、
  非ページ化 / 根は初回ロード、ページはページ導入時に見る(F4)。
  `PatchMeshStreamingPageForSlot`(:463-491)は `triangleOffset` を足すだけ = 表も一緒に動く(不変)。根ブロックの区画(:323-394)・`WriteSection`(:99-113)は
  `ClusterSection` の語をそのまま書くので不変。
- **F4 ロード検査(fail-loud)**: 検査の本体は 1 つの純関数 `ValidateMeshletMaterialTables(headers, triangleWords(区画), maxSlot, outError)`(`RenderMesh.h` に公開。
  印の付いたクラスタの表が三角形区画の中に収まり F2 の不変条件を満たし、全 slot(単一材質の slot も)≤ maxSlot。`maxSlot = max(subMesh.materialSlot)`)で、**読み手が 3 つ**ある
  (`MeshletBoundaryPricing.md` D12 の検査をここで実装。今は cook の構造が保証していて読み手は検査していない):
  1. **非ページ化 + ページ化の根ブロック**: `ReadMeshAsset*`(`RenderMesh.cpp` :1420-1466 の根のクラスタの語の検査の隣、非ページ化は :1553-1556 の直後)。外れたら**ロード失敗**。
     根のクラスタの語の検査(:1457-1465 `(packed >> 24) != 0` は三角形語だけを見る)は `triCount` 語までのままで、表の語は別に検査する。
  2. **スキンメッシュ**(本体 `SkinnedMesh.cpp` :636-645 と全離散 LOD :704-716。今は meshlet の検査が無い)。同じ関数で、外れたらロード失敗。
  3. **ページのクラスタ**: 初回ロードではページの本体を読めない(`RenderMesh.cpp` :1467-1480 はヘッダの範囲だけ)ので、**ページ導入時**の
     `ValidateMeshStreamingPage(page, bytes, headers, maxSlot)`(引数を足す。`MeshStreamer.cpp` :560-575 が呼ぶ)で同じ検査をする。外れたページは今の契約どおり
     **常駐にしない + Error ログ**(:566-571「粗いクラスタのまま描く」)= ロード失敗ではないが黙らない。cook 側(`BuildMeshStreamingLayout`)は各ページを `WriteSection` した直後に
     同じ関数で検査し、外れたら **cook 失敗**(ページの表が壊れた cooked を書かない)。
  cooked 監査(`MeshletCookedAssetAuditTest.cpp` :188-203)も同じ関数で、非ページ化 / 根 / 全ページ / スキンの本体と LOD を検査する。
  `product.meshletTriangleCount`(:786)は配列長のまま(表の語を含む)。
- **再 cook の範囲**: 全メッシュ(`ToolSourceStamp`)+ 全マテリアル(`MeshletGpuScene.slang` / `VisBufferResolveQuad.slang` の変更 = `ZnShaders/` の内容ハッシュ)。
  product の版は上げない(欄を足さない)。RenderCheck は全シナリオ(`gpu-validation` 含む)で、DAG が変わる = 切り口が変わるので Golden の差は出る前提。

### 2.2 cook(K1〜K10。`BuildMeshlets.cpp`)

- **K1 DAG はメッシュ全体で 1 本**(`MeshletBoundaryPricing.md` D6 を継承)。Phase 2 のサブメッシュごとのループ(:2443-2459)をやめ、`currentLevel` = 全サブメッシュの
  LOD0 クラスタの連結。`BuildDagLevel`(:1123)から `materialSlot` を外し、`BuildCrossSubmeshLock`(:401)は従来経路(K8)だけに残す。`permanentLock`(:2427)= `pinnedVertexLock` だけ。
  グループ化(`PartitionClustersWeighted`)は位置の共有だけを見るので、混ぜればサブメッシュをまたいで隣接になる(`positionRemap` はメッシュ全体で 1 回 :2422-2424)。
  `LockGroupBorders`(段ごと)と `openBorder`(sloppy の固定)は不変。
- **K2 LOD0 はサブメッシュごとにクラスタ化したまま(3a)。** LOD0 の index・`subMeshUvDensity`(`RenderMesh.cpp` :603-620 は `mesh.indices` のサブメッシュ範囲から =
  クラスタ化に依らない)・RT の LOD0(非ページ化は `mesh.indices` 全体)は不変で、LOD0 のクラスタは全部単一材質 = 印は粗い段だけ。
  **3b(LOD0 もメッシュ全体で 1 回の `BuildAndEmit`)は `MeshletBuildOptions::lod0WholeMesh` で A/B する**(狙い = 材質境界の小さな端数クラスタの減り。
  `MeshletCookQuality.md` §12.5: 発行クラスタの partial は上位 12 で 8.9%(Spatial 21.0%)、全体で 12.4%(35.5%)。Greedy が index 非隣接の材質境界をまたぐかは未確認 = §7)。
  3b では `KeepsMaterialSlotPartition` の「LOD0 は単一材質」の期待が成り立たないので、テストは `lod0WholeMesh = false` で固定する。
- **K3 簡約後の三角形の材質 = 局所 index で運ぶ + 多数決**(同書 D7 の機構。段階 3 でも必要): `WorkCluster` に `triangleSlots`(三角形並列)を足し、グループの三角形の材質は
  子クラスタの範囲表から引く。グループ局所配列: key `(globalIndex, slot)` → local(位置・属性を元からコピー、`lock[local] = lock[global]`。**頂点は足さない** =
  SkinnedMesh のウェイト並列(`MeshCookHostApi.cpp` :186-187)を壊さない)。属性 = [法線 3, UV0 2, (色 4), (UV1 2), one-hot k](k = グループに現れる slot 数)。
  重み = `MeshletBuildOptions::materialAttributeWeight`(既定 0.5。0 なら「罰金なし = 局所 index の分割だけ」を同じ実装で測れる)。
  出力三角形 t の材質 = 3 局所頂点の slot の**多数決**(2 対 1 は多数側、3 つ違えば最小。純関数 `MajorityMaterialSlot(a, b, c)` を `RenderMesh.h` に公開)。
  妥当性: meshopt は既存頂点へ潰すだけなので出力の各角は入力の `(global, slot)` のどれか = 材質は入力の材質の 1 つ。多数決が変わる = 境界が 1 三角形動いた。
  **k の上限**: `attribute_count ≤ 32`(`meshoptimizer.h` :535)で基本次元は最大 11(5 + 色 4 + UV1 2)→ `kMaterialOneHotLimit = 32 − 基本次元`(≥ 21)。
  段階 3 では k = グループの slot 数で上限が無い(多材質クラスタ × 10)ので、**k > 上限のグループは one-hot 無しで簡約し `groupsMaterialChannelDropped` に数える**
  (到達しうる経路なので作る。Lock へ戻すフォールバックは作らない)。
- **K4 簡約後の処理**: 簡約の直後に `material(t)` を出し、以後 index 列と `triangleSlots` を**同じ順で**持つ。`PruneFreeComponents`(:495。index 列を in-place に詰める)に
  並列配列の詰めを足す。**sloppy(:1452。位置だけの格子併合 = 出力三角形の材質を復元できない)は 2 材質以上のグループでは退避しない**
  (`groupsSloppySkippedMultiMaterial`。段階 3 では境界グループが全部該当する。損は L11 だけなら小 = 未計測 §7)。`DiscontinuityEdges`(:2034)に `triangleSlots` を渡し、
  種類 `kMeshDiscontinuityMaterial = 1u << 3` を足す(`RenderMesh.h` :185 の予告)= 材質境界のずれ・消失は D2' が段の誤差に入れる。`AttributeWeightScaleOf` /
  `ErrorEdgeLimit` / `MaxSampleDistance` は global index で不変。持ち越しは `WorkCluster` ごと(`triangleSlots` も一緒)。
- **K5 クラスタ化と三角形の同一性**: `meshopt_buildMeshlets*`(:339-355。Greedy / Spatial / Flex とも入出力の形は同じ)に global index 列を渡す。出力三角形 → 入力三角形の対応は
  返らないので、入力三角形を key = 順序付き 3 つ組 → 三角形番号の**多重集合**に登録し、出力三角形ごとに局所頂点を入力 index に戻して引き、1 つ消費して slot を得る。
  角の順の保存はヘッダ未記載(未確認 §7)なので、引けなければ巡回 3 通り `(a,b,c) / (b,c,a) / (c,a,b)` でも引く(鏡映 `(a,c,b)` は引かない = 表裏の面を区別)。
  **全入力三角形がちょうど 1 回消費されなければ cook 失敗**。引く順は **`meshopt_buildMeshlets*` → (`kOptimizeClusters` なら `meshopt_optimizeMeshletLevel`)→ 引き**:
  最適化は三角形の並びも頂点の並びも変える(:772-782「Reorders meshlet vertices and triangles」)ので、最適化の**前**に引いた並列配列は最適化で対応が壊れる。
  最適化の**後**に引けば、角の回転(level ≥ 1)は巡回の引きが吸収し、並びの変更は「局所頂点 → 入力 index」の復元で吸収する。
- **K6 発行**: クラスタごとに三角形を slot で**安定ソート**し、範囲表を作って `EmitMeshlet`(`triangleSlots` を受ける)。1 材質なら従来の `counts`(表なし)、2 材質以上なら
  F1 の印 + F2 の表。範囲 > 64 → cook 失敗(メッシュ名・クラスタ番号を出す)。順序は **最適化(任意)→ 同一性の引き → 安定ソート → 表**
  (`meshopt_optimizeMeshletLevel` を範囲ごとに掛けると他の範囲の index が壊れる(頂点も並べ替える)ので、掛けるならクラスタ全体に。安定ソートは最適化が作った
  相対順を範囲の中で保つ)。並べ替えと表の生成は純関数 `BuildMeshletMaterialTable(triangles(局所 3 つ組), triangleSlots) → {並べ替え後の三角形, 並べ替え後の slot, 範囲表}`
  (`RenderMesh.h` に公開。T1 が直接検査する)。`WorkCluster.indices / triangleSlots` は並べ替え後の順で取り出す(`ExtractIndices` :266-280 の延長)。
- **K7 `meshletSubMesh` は廃止**(`RenderMesh.h` :413-414、`BuildMeshlets.cpp` :2370 / :2400 / :2458、`BuildMeshStreamingLayout.cpp` :141-146 / :431)。
  代用形状(:420-456)は既に三角形ループ(:439-447)なので、三角形ごとに「slot(印なら表、でなければ `slotField`)→ その slot を持つ**最小番号**のサブメッシュ」
  (決定的な逆引き表)で `fallbackBySubMesh` に積む。`fallbackRanges` は subMeshes と同じ番号・並びのまま(`materialSlot` :454 不変)。空の範囲は許される
  (`MeshStreaming.md` :360)。同じ slot の複数サブメッシュは代用形状の `uvDensity` だけ番号で違う(描画は同じ)。
- **K8 集合体(植生)と QEM opt-in は従来経路**(サブメッシュごとの DAG + `BuildCrossSubmeshLock`)。集合体: `MergeLeafElements`(:1355)が材質を見ずに近接要素を組み、
  `FoliageMeshletTest.cpp` :182 は `SlotOf == kLeafSlot` で葉面積を数える = 1 材質の発行のまま(印は出ない)。QEM: 属性 11 固定・`StaticMeshVertex` 直読み・頂点追加で
  局所 index の対応が成り立たない。切り替えは `options.aggregateGeometry || options.quadricSimplify` の 1 か所(今の Phase 2 ループを従来経路として残す)。
  SkinnedMesh(`MeshCookHostApi.cpp` :231 / :250)は同じ `BuildMeshlets` を通るので全体 DAG + 多材質クラスタ(離散 LOD ごとに 1 本。頂点を足さないのでウェイト並列は保たれる)。
  他の呼び手(`EffectPreviewController.cpp` :211、`MaterialPreviewController.cpp` :141、`FoliageFeature.cpp` :65)は単一サブメッシュ = 変わらない。
- **K9 診断の欄**(`RenderMesh.h` :782-869、`BuildMeshlets.cpp` :2559-2619 の足し込み、印字 `MeshletCookedAssetAuditTest.cpp` :1073-1105):
  残す(意味変更): `lockedSubmeshBorder`(全体 DAG では 0。従来経路と `pinnedVertexLock` で立つ)、`uniquePositions`(メッシュ全体で重複なし)、`dagLevels`、`clustersPartial`
  (主な効果指標)、`MeshletDagMetrics.rootClusterCount`(理想 1)。
  足す(グループ側): `materialBorderPositions`、`groupsMultiMaterial`、`groupsMaterialVanished`、`groupsSloppySkippedMultiMaterial`、`groupsMaterialChannelDropped`、
  `groupMaterialCountMax`(k の最大)。足す(発行側): `clustersMultiMaterial`、`materialRangeHistogram[4]`(1 / 2 / 3 / 4+ 範囲)、`emittedMaterialRanges`、
  `materialRangeCountMax`。印字 `positions lock: submesh% / border% | seam% / material%`、`emitted: … multi% ranges/cl`。
  恒等式(`DagLevelDiagnosticsMatchCookOutput` に足す): `groupsMultiMaterial ≤ groups`、`groupsMaterialChannelDropped ≤ groupsMultiMaterial`、
  `groupsSloppySkippedMultiMaterial ≤ groupsMultiMaterial`、`clustersMultiMaterial ≤ clusters`、Σ `materialRangeHistogram` = `clusters`、
  `emittedMaterialRanges ≥ 2 × clustersMultiMaterial`、`materialRangeHistogram[0] = clusters − clustersMultiMaterial`。`AccumulateMeshletBuildDiagnosticsCoversEveryField` に追従。
- **K10 cook 失敗の条件(黙って丸めない)**: slot > 0xFEFF、1 クラスタの範囲 > 64、K5 の同一性の引き損ね(消費が 1 回でない)。いずれもメッシュ名・段・クラスタ番号を出して失敗。

### 2.3 ランタイム(R1〜R11)

- **R1 解決関数(`MeshletGpuScene.slang` :221 `MeshletMaterialSlot(header)` の直後)。** パス同士は import 不可なので、`Passes/*` と `ZnShaders/Shading/*`(cook 済み resolve)の
  両方から同じ実装を読める唯一の置き場。足すもの(§3.2 に本体):
  `kMeshletMultiMaterialTag` / `kMeshletMaxMaterialRanges`、`MeshletIsMultiMaterial(header)`、`MeshletMaterialRangeCount(header)`(単一材質 = 1)、
  `struct MeshletMaterialRange { slot, firstTriangle, triangleCount }`、`LoadMeshletMaterialRange(meshletData, trianglesOffsetBytes, header, r)`(単一材質は r = 0 で全三角形)、
  `MeshletMaterialSlotOfTriangle(meshletData, trianglesOffsetBytes, header, triangleIndex)`(印が無ければ header から = 追加ロード 0)、
  `LoadMeshletSlotRecordOfTriangle(slotsSrv, meshletData, instance, header, triangleIndex)`、
  `MeshletAnySlotHasBucketFlag(slotsSrv, meshletData, instance, header, sceneHasFlag, flag)`(保守的「いずれかの範囲」。単一材質 = 従来の 1 ロード)。
  既存の `MeshletSlotIsMasked / IsTwoSided / MeshletSlotHasBucketFlag(header)`(:258-279)は、印の付いた header で呼ぶと slot ≥ 0xFF00 でスロット表を範囲外読みするので、
  呼び手を全部差し替えて**削る**(残すと誤用がコンパイルを通る)。`MeshletMaterialSlot(header)` は `MeshletSingleMaterialSlot` に改名し、呼び手を限定する。
- **R2 呼び手(18 か所。grep `MeshletMaterialSlot(|MeshletSlotIsMasked(|MeshletSlotIsTwoSided(|MeshletSlotHasBucketFlag(` の定義以外)**:
  `VisBufferRaster.slang` :116 / :120 / :255、`VisBufferSwRaster.slang` :208 / :213、`MeshletCull.slang` :919 / :952、
  `MeshletShadowRaster.slang` :141 / :143 / :217、`MeshletShadowBin.slang` :79、`MeshletShadowSwRaster.slang` :191 / :192、`MeshletStats.slang` :67、
  `DebugView.slang` :637 / :1031 / :1112、`VisBufferResolveQuad.slang` :49(→ `VisBufferResolve.slang` :112 / :323、`VisBufferResolveBin.slang` :141 は署名不変)。
- **R3 HW 不透明 MS = 範囲単位(選択肢の比較)。** 今は 1 グループ = 1 クラスタで `SetMeshOutputCounts` は 1 回(:125-127)、片面 dispatch → 両面 dispatch(cull None)→
  Masked バケット dispatch ×B が同じ起動引数で全スロットを回り(`VisBufferPass.cpp` :204-226)、各クラスタはちょうど 1 つの dispatch で描かれる。

  | 案 | 仕組み | 費用 | 評価 |
  |---|---|---|---|
  | (a) 縮退 | 全三角形を出し、担当外を index (0,0,0) か `SV_CullPrimitive` で捨てる | 出力は常に triCount 本。`SV_CullPrimitive` はリポジトリに使用例なし(Slang 対応 = 未確認) | 無駄が多い。採らない |
  | (b) プレフィックス和 | 三角形ごとの述語 → `WavePrefixCountBits` + groupshared + barrier → 詰めて出力 | wave 命令 + barrier(128 スレッド = 4 wave) | 一般解だが三角形が材質順なので不要 |
  | **(c) 範囲単位(採用)** | 担当三角形 = ≤ R 個の**連続範囲の和**。グループ一様のスカラーループで `keep[r]` と排他和を出し `SetMeshOutputCounts(vertexCount, Σ)`、スレッド t を (範囲, `first + t − base`) に写す | 一様のスカラー演算だけ。表の読みは**論理的に** ⌈R/4⌉ `Load4`(≤ 4 範囲 = 1 回)+ スロット表 R ロード。§3.2 の擬似コードは分かりやすさ優先で範囲ごとの一様 `Load` を 2 回走査する(同じ語 = キャッシュに乗る)形で書いてあり、実装では ≤ 4 範囲を `Load4` 1 回で読んで 2 走査で使い回す(生成 DXIL の命令数は実装時に確かめる = §5)。wave 命令・barrier・縮退なし。単一材質 = 範囲 1 = 今と同じ | 採用。頂点は今どおり全部出す(頂点集合はクラスタ共有) |

  述語: 不透明 = `!masked(rec_r) && (twoSided(rec_r) == (twoSidedPass != 0))`。`hasMaskedBuckets == 0` / `hasTwoSidedBuckets == 0` の短絡は今どおり(スロット表を読まない)。
  payload は**元の**三角形番号(`((slot << 7) | tri) + 1`。形式不変)。各三角形はちょうど 1 つの dispatch で 1 回だけ描かれる(範囲は排他)ので二重描画も欠けも無く、
  深度タイの決め方(`Greater` `VisBufferPass.cpp` :68 = 同値は先に描いた方が残る。dispatch 順は固定)も不変。
- **R4 Masked MS(:249-259)**: `keep_r = bucket(rec_r) == maskedRasterBucket`、`primitive.paramOffsetBytes = rec_r.x`(範囲ごとに違う。per-primitive 属性なので
  `VisBufferMaskPrimitive` の契約と cook 済みマスク PS は不変)。
- **R5 SW ラスタ(`VisBufferSwRaster.slang` :205-213 / :249-290、`MeshletShadowSwRaster.slang` :191-192 / :279-293)**: `twoSided` **と Masked** を三角形ごと
  (`t` → 範囲 → slot → フラグ。印の無いクラスタは今と同じ一様判定。Masked の三角形は `continue`、両面は引数に)。`RasterizeProjectedTriangle / RasterizeShadowTriangle` の引数は不変。
  Masked を三角形ごとにする理由: **全 SW モード**(`r.VisBuffer.SwRaster 1`。`VisBufferSwRasterPass.cpp` :69-71 = `useSlotClass = false`)はカリングの分類を使わず
  全クラスタが SW に来て、Masked は materialize 後の `AddMaskedPass`(`VisBufferPass.cpp` :359-370)が HW で追記する。クラスタ単位で「いずれか Masked → 飛ばす」にすると
  混在クラスタの不透明の範囲が誰にも描かれない(穴)。ハイブリッド(R6 が「いずれか Masked → HW」)では Masked の範囲は SW に来ないので、三角形ごとの判定は印の付いた
  クラスタだけが払う。影の SW はハイブリッドだけ(`r.Shadow.Meshlet.SwRaster` = 小さいクラスタだけ SW・Masked は HW。`PipelineCommon.cpp` :48-52)だが同じ形にする
  (`active = !masked`(:191)を三角形ごとの `continue` に = 分類に頼らない)。SW/hybrid の分類はカリングで 1 回だけ(`MeshletCull.slang` :940-943 の契約)を保つ。
  SW は 64 bit `InterlockedMax(depth<<32 | payload)`(:2-8 / :143-146)で同深度は payload の大きい方 = 決定的・不変。
- **R6 カリング**: TwoSided のコーン(:917-923)と Masked → HW(:951-957)は `MeshletAnySlotHasBucketFlag`(保守的)。可視リストは 1 クラスタ 1 スロット(:927-928 凍結)、
  `slotClass` もスロット並列(:1024-1028)なので、同じクラスタを SW と HW の両方に置く「Masked の範囲だけ HW」の分担は**採らない**(C4)。
  読む相手は切り口で「描く」と決めたクラスタだけ(ページ化は :853-856 の `return` の後)= 常駐 = F2 の表を読める。
- **R7 影のビン = 多重所属。** 今の契約(`ShadowOpaqueBins.md` §3 :44-47、`MeshletShadowBin.slang` :59-100): 可視リストの要素(= クラスタ)は Masked のバケットのビン /
  不透明の片面 / 両面のどれか**ちょうど 1 つ**に入るか、SW 区画なら入らない。

  | 案 | 内容 | 評価 |
  |---|---|---|
  | **(a) 多重所属(採用)** | 要素は自分の範囲が属するビンの集合に**1 回ずつ**入る。`ClassifyElement` はビン集合(不透明 2 bit + Masked のバケット一覧。同じバケットは 1 回 = 重複除去)を返す。Classify / Scatter: `opaque0` / `opaque1` は述語ごとの `WaveReserve`(:113-128)が既にあるので、1 レーンが両方に入れるよう :158-161 / :196-212 の「どれか 1 つ」の分岐を外し、Masked のバケットは範囲ごとに原子加算。`binnedList` の要素(u32 = slot)・ビン数・起動の形は不変。各ビンの MS は印の付いたクラスタだけスロット表を読み、自分のビンの範囲(不透明: `!masked && twoSided == bin`、Masked: `bucket == maskedShadowBucket`)だけを R3(c) で出す | 要素の形・ビン数・起動が不変。頂点変換はビンごと(多材質クラスタが k ビンに入れば k 回 = 今の「両面 dispatch で読み捨て」と同程度) |
  | (b) (要素, 範囲) を要素に | `slot:25 \| range:7`(capacity 2^23 = `MeshletScene.h` :364 に収まる)。1 グループ = 1 範囲 | 範囲ごとにグループ = クラスタの頂点を範囲数だけ変換し直す。採らない |
  | (c) クラスタを主材質のビンに 1 回 | 1 要素 1 ビンを保つ | Masked の範囲が不透明ビンに入って**描かれない**(マスク PS が無い)= 誤り。採らない |

  契約文(§2.4): 「全ての有効な (要素, 範囲) はちょうど 1 つのビンに入り、要素は自分の範囲が属するビンの集合にちょうど 1 回ずつ入る(多重所属)。SW 区画の要素は入らない」。
  `opaqueHwOnly`(SW 区画の除外 :90-97)はクラスタ単位のまま。
  **所属リストの容量(多重所属で延べ所属数が可視数を超えうる)**: 今は `binnedList` = `cull.capacity` 要素(`MeshletShadowPass.cpp` :370-371 `capacity × 4 B`)で、
  「1 要素 = ちょうど 1 ビン」が Σ ≤ capacity を保証していた。Reserve(:174-182)は累積するだけ・Scatter(:185-215)は容量を見ずに書くので、多重所属のままでは範囲外書き。
  決定:
  - `binnedList` の要素数 = `capacity × kShadowBinMembershipBudget`(定数 **2**。`MeshletShadowPass.h` に置き、`MeshletShadowBin.slang` の `binnedCapacity` 定数(cbuffer)へ渡す)。
    根拠: 所属数が 2 以上になるのは「片面・両面・Masked のバケット」を**またぐ**多材質クラスタだけ(不透明の片面材質を 3 つ混ぜても片面ビン 1 回)。多材質クラスタは粗い段だけ
    (K2)で、その中で分類をまたぐものはさらに少ない = 予算 2 は十分に余裕(実測は §5 の `shadowBinMembership` で見る)。
  - **超過は黙らない**: Reserve は各ビンの `count` を `min(count, binnedCapacity − min(offset, binnedCapacity))` に**丸めて** `ranges` / `args` に書き(offset は丸めない累積のまま =
    ビン同士の区画が重ならない)、`binCounters` の末尾 2 語に **毎回**(超過の有無に依らず)`shadowBinMembership = total` と `shadowBinOverflow = total > binnedCapacity ?
    total − binnedCapacity : 0` を書く(render graph のバッファは中身を初期化せずに再利用される(`RenderGraphPool.cpp` :247-256)し、Prepare の 0 クリア(:133-139)は
    `binCount` 語だけなので、書かないフレームに前の値が残る)。Scatter は `position < binnedCapacity` のときだけ書く(超えた要素はその影に欠ける)。
    **通知は `stats.Meshlet` に依らない**(`MeshletStats` は既定 0 で読み戻しも無効 = `MeshletStats.cpp` :21 / :59-66 / :123-125): `MeshletShadowPass` が自前の常時オンの
    読み戻しリング(`MaxFramesInFlight × 2 語`。`MeshletStats::_readback` と同じ作り = pass の中で `CopyBuffer`、`MaxFramesInFlight` 後に読む)を持ち、
    超過を初めて見たフレームで警告ログを 1 回出す(可視リストの容量超過と同じ流儀 = `MeshletScene.cpp` :531-538 は統計に依らない)。`stats.Meshlet` が有効なら同じ値を欄にも出す。
    ビン集合は 1 フレームに複数できる(CSM の各カスケード `CascadedShadowRenderer.cpp` :453 / :644 + ローカルライトごと `LocalShadowRenderer.cpp` :144)ので、
    フレームごとの **累積バッファ**(RG の 2 語。フレームで最初のビン集合の Prepare が 0 クリア)に各 Reserve が `InterlockedAdd` し、各ビン集合の pass が累積の現在値を
    リングの同じスロットへ `CopyBuffer` する(後の pass の copy が前を上書き = 最後のビン集合の copy がフレームの合計。ビン集合の数を CPU が知る必要が無い)。
    1 スロットのうち 1 フレーム分 = 2 語で足りる。
  - 実装の注意: `ClassifyElement` の Masked のバケット一覧を `uint[64]` の配列(レジスタ)で持たない。範囲 r の Masked を数える条件は「r より前の範囲に同じバケットが無い」
    (一様な二重ループ。R ≤ 4 が普通なので安い)= 配列なしで重複除去できる。Classify と Scatter で同じ関数を通す(計数と書き込みの集合が一致)。

  `MeshletShadowMasked.md` §3.1 の分担表(スロット単位)は意味を変えない: 「Masked・影用 PSO なし」の slot の範囲は
  メッシュレット影では描かず、従来経路の packet がそのサブメッシュ(LOD0 の index 範囲)を描く(今はクラスタ単位で同じこと)。
- **R8 影 MS**: ビン無しの全体起動(:137-146)は R3 と同形、Masked 影 MS(:216-222 / :246-255)は R4 と同形、ビンの起動は R7。
- **R9 リゾルブ(`VisBufferResolveQuad.slang` :39-50)**: `FetchResolveSlotRecordFrom` の最後を `LoadMeshletSlotRecordOfTriangle(…, payload & 0x7F)` に。署名(payload を受ける)は
  不変なので `VisBufferResolve.slang` :112 / :323、`VisBufferResolveBin.slang` :141-143 は不変。費用: 今 = 可視リスト `Load2` + インスタンス `Load4` + メッシュ `Load4`(+48)+
  ヘッダ `Load4` + スロット `Load2` = 5 ロード / 画素(メッシュレコードの他の `Load4` は使わない欄 = コンパイラが消す)。段階 3 で**新しく要るデータ**: `trianglesOffsetBytes`
  (メッシュレコード byte 68 = `Load4(+64)`。今の `FetchResolveSlotRecordFrom` は使わない)と範囲表。多材質の画素 = **+1 `Load4`(レコード +64)+ ⌈R/4⌉ `Load4`(表)**
  (範囲 ≤ 4 なら +2 ロード)。単一材質の画素は、レコード +64 の読みを `MeshletIsMultiMaterial(header)` の分岐の**中**に置けば +0(分岐の外に出れば全画素 +1 `Load4`。
  生成 DXIL で確かめる = §5。ページ化メッシュは `trianglesOffsetBytes = 0` でもレコードから読む形は同じ)。payload の 7 bit 三角形番号
  (`VisBufferResolve.slang` :118)は既に全消費者が持つ = 形式不変。バケットは画素の slot から引く(:141-143)ので quad 分類・タイル詰め・`gResolveTwoSided`
  (`VisBufferResolvePass.cpp` :400-403 / :480-481 バケット単位)は不変。
- **R10 DebugView / Stats**: `DebugView.slang` :636-637(「いずれか Masked」)、:1028-1033 / :1112(画素の三角形番号 :252-256 で三角形の slot)。`MeshletStats.slang` :64-81 は
  Masked のクラスタ数 = 「いずれか」、三角形数 = Masked の範囲の `triCount` の和。統計の欄に `multiMaterialClusters`(§5 の実効費用の説明変数)と、影ビンの
  `shadowBinMembership`(延べ所属数)/ `shadowBinOverflow`(R7 の超過。0 でなければ警告ログ 1 回)を足す。
- **R11 不変の根拠**: RT = BLAS が `SubMeshes()` ごと(`RayTracingScene.cpp` :243-262。非ページ化は LOD0 の全 index、ページ化は代用形状)、ShadeEntry(:343)・`ForceOpaque`
  (:313-324)もサブメッシュの slot、スキン(`SkinningFeature.cpp` :467-468)も同じ = クラスタ・表を読まない。TextureStreamer = `SubMeshes()` × `uvDensity` × `slotMaterials`
  (`TextureStreamer.cpp` :691-700)で `uvDensity` は LOD0 の index 範囲から(K2)= 不変。ピッキング / 選択マスク / velocity = 材質を読まない。`MeshletScene` のスロット表
  (`max(subMesh.materialSlot)+1` :65-73 / :320-325)・`hasMasked`(:329-333)・バケットは不変(多材質クラスタの slot も subMeshes の slot の集合に入る = F4 で保証)。
  階層カリング・cullInfo・ページ・依存・`IsPagedMesh`(:187-190)は材質を読まない。植生インポスタ・GPU 生成の範囲は集合体 cook(K8)なので印は出ない。
  地形 / 海(`GridTopology.cpp` :40)は slot 0。
- **nonuniform の付け所**(`AGENTS.md` §4): 解決関数は `meshletData` を**呼び手のハンドル**で受ける(`MeshletData()` = nonuniform 付き: リゾルブ・分類 CS・カリング・影ビン・
  影 SW(1 グループに複数クラスタ `MeshletShadowSwRaster.slang` :164-171、nonuniform の理由 :169)・DebugView・Stats / `MeshletDataGroupUniform()`: 不透明・Masked・影の MS、主ビューの SW ラスタ)。
  同じ関数で両方を使わない(DXIL 検査が印の混在を拒む :90)。`slotsSrv` は一様なハンドルで offset だけが変わる(今と同じ)。画素ごとの三角形 → slot → スロット表の offset は
  値であって資源 index ではない = 新しい nonuniform は増えない。

### 2.4 契約変更(実装時に書き換える文)

| 文書・場所 | 今の文(要旨) | 新しい文 |
|---|---|---|
| `RenderMesh.h` :112 `counts` | `vertexCount \| triCount<<8 \| materialSlot<<16` | 「`vertexCount \| triCount<<8 \| slotField<<16`。`slotField < 0xFF00` = 単一材質の slot、`>= 0xFF00` = 多材質(下位 8 bit = 範囲数 2..64)で、三角形語の直後に範囲表 `{slot:16 \| firstTri:8 \| triCount:8}` × 範囲数(slot 昇順・連続・全三角形を覆う。三角形は slot 順)」 |
| 同 :360 `MeshStreamingPage.triangleCount` | 三角形 u32 の数 | 「三角形と範囲表の語数(頂点参照の直後)」 |
| 同 :141 / :151 `rootClusterCount` | 完全収束 = サブメッシュ数 | 「完全収束 = 1(集合体・QEM opt-in の従来経路ではサブメッシュ数)」 |
| 同 :185 | 材質の境界(段階 2)は将来ここに足す | 「`kMeshDiscontinuityMaterial`(三角形の材質が違う辺)」の定義に置き換える |
| 同 :413-414 `meshletSubMesh` | クラスタ → サブメッシュ | 削除 |
| 同 :753 `BuildMeshlets` | サブメッシュ単位で meshlet 化する(meshlet はマテリアルスロットを跨がない)。LOD は各段でサブメッシュ index を簡約 | 「LOD0 はサブメッシュごとにクラスタ化(単一材質)。LOD の DAG はメッシュ全体に 1 本で、粗い段のクラスタは材質をまたぎ、三角形を材質順に並べた範囲表を持つ(`MeshletMultiMaterialClusters.md`)。集合体・QEM opt-in はサブメッシュごとの DAG のまま」 |
| `BuildMeshlets.cpp` :396-400(`BuildCrossSubmeshLock` の説明)/ :2548 | サブメッシュごとに別の DAG を積むので固定する / 完全収束 = サブメッシュ毎に 1 本 | 「従来経路(集合体・QEM opt-in)だけ。全体 DAG の経路では材質境界は固定せず、材質の違いは one-hot の罰金と不連続線のずれ(D2')に入る」/「完全収束 = 1」 |
| `MeshCookHostApi.cpp` :47-48 | meshlet はサブメッシュ単位で生成され counts に materialSlot を焼くため、remap は BuildMeshlets より前 | 「クラスタの範囲表と counts に materialSlot を焼くため、remap は BuildMeshlets より前(契約は不変)」 |
| `MeshletGpuScene.slang` :218 | counts フィールドのデコード(vertexCount \| triCount<<8 \| materialSlot<<16) | F1 の文 + 「三角形の slot は `MeshletMaterialSlotOfTriangle`。header から直接 slot を引かない」 |
| `MeshletScene.cpp` :63-64 | meshlet の counts に埋まる slot が範囲外参照にならないよう submesh 数ぶん確保する | 「クラスタの範囲表 / counts に埋まる slot は読み込み時に `max(subMesh.materialSlot)` 以下と検査済み(`RenderMesh.cpp`)。表は submesh 数ぶん確保する」 |
| `ShadowOpaqueBins.md` §3 :45 | 全ての有効な要素はちょうど 1 つのビンに入るか、SW 区画なら SW ラスタが描く | 「全ての有効な (要素, 範囲) はちょうど 1 つのビンに入り、要素は自分の範囲が属するビンの集合にちょうど 1 回ずつ入る(多重所属)。SW 区画の要素は入らない。各ビンの MS は自分のビンの範囲だけを出す。所属リストの容量 = 可視数 × 2(`kShadowBinMembershipBudget`)で、超過は丸めて `shadowBinOverflow` に数え警告する(R7)」 |
| `MeshStreaming.md` §6(ページ導入の検査) | 中身も確かめる(頂点参照・三角形のクラスタ内番号) | 「+ 印の付いたクラスタの範囲表(F2 の不変条件・slot ≤ maxSlot)。`ValidateMeshStreamingPage` に maxSlot を渡す」 |
| `MeshStreaming.md` :218-219 / §4.1 ページの形 | ページは [頂点参照][三角形 u32 × triangleCount][頂点] | 「[頂点参照][三角形と範囲表の語 × triangleCount][頂点](印の付いたクラスタは三角形語の直後に範囲表)」 |
| 同 :47 | `MeshletSlotIsTwoSided` と同じスロット表の語で判定する | 「範囲ごとに `LoadMeshletMaterialRange` → スロット表の語で判定する(MS と同じ関数)」 |
| `MeshletShadowMasked.md` §3.1 :42 | 分担の単位 = スロット(サブメッシュ) | 「分担の単位 = スロット(クラスタの範囲)。クラスタは複数の範囲を持ちうる。『影用 PSO なし』の slot の範囲は描かず、従来経路がそのサブメッシュを描く」 |
| `MeshletRevision.md` A4 :228 | サブメッシュ境界は位置で固定する | 「サブメッシュ境界は固定しない。DAG はメッシュ全体に 1 本で、クラスタは材質をまたぐ(範囲表)。グループ境界の固定は位置で(複製も全部)。集合体・QEM opt-in だけサブメッシュごと」 |
| 同 :237-238 わざと壊す一覧 | 「Protect を外す」で落ちる | 「Protect を外す」は削る(段階 1)。代わりに「多数決を固定値にする・範囲表のソートを外す・同一性の引きを 1 つ飛ばす・範囲の採否を反転する」(§4) |
| `VertexColorUv1.md` §2.5 :97-100 | 色の境界が粗い LOD でも残る / テストは境界の頂点が消えないこと | `MeshletBoundaryPricing.md` §3 の段階 1 の文(境界は固定せず、ずれが段の誤差に入る)。本書では変えない |
| `MeshStreaming.md` :360 | 代用形状の submesh は product の submesh と同じ番号・並び(空の submesh もある) | 「同じ番号・並び。三角形は自分の slot を持つ最小番号の submesh に入る(多材質クラスタの三角形は範囲ごとに分かれる)。空の submesh もある」 |
| `MeshletCookQuality.md` §0 | サブメッシュごとに LOD0 をクラスタ化し…段ごとに繰り返す | 「LOD0 はサブメッシュごと。DAG はメッシュ全体に 1 本(集合体・QEM opt-in を除く)。粗い段のクラスタは材質をまたぎ範囲表を持つ」 |
| `MeshletBoundaryPricing.md` §2 段階 2(D6〜D8'')・付録 A | 親を材質で分けて 1 材質クラスタを保つ / 段階 3 の見積り | 段階 2 は廃止(D6 / D7 / D9 / D10 / D12 / D13-2 は本書の K1 / K3 / K8 / F4 / K9 に移る。D8 / D8' / D8'' は K3 / K4 に置き換え)。付録 A は本書へ差し替える。**同書は別ワークフローが編集中なので本書では書き換えない** |

## 3. アルゴリズム

### 3.1 cook(`BuildMeshlets.cpp` の擬似コード)

```
BuildMeshlets(mesh, options):
  if options.aggregateGeometry || options.quadricSimplify:
    従来経路(Phase 1 サブメッシュごと → Phase 2 サブメッシュごとの DAG + BuildCrossSubmeshLock)。印は出ない
  Phase 1(K2): サブメッシュ s ごとに BuildAndEmit(indices_s, triangleSlots = [slot_s] × n)   // LOD0 = 単一材質
              (lod0WholeMesh なら mesh.indices 全体 + subMeshes の範囲から triangleSlots を作って 1 回)
  currentLevel = 全サブメッシュの LOD0 クラスタの連結(WorkCluster{indices, triangleSlots, meshletIndex, error})
  permanentLock = pinnedVertexLock だけ(BuildCrossSubmeshLock は呼ばない)
  for level in 1..kMaxDagLevels: BuildDagLevel(mesh, currentLevel, …)   // materialSlot 引数なし

BuildDagLevel(グループ g):
  tris = members の三角形(global index 3 つ + slot)         // slot は子の triangleSlots から
  slots = tris に現れる slot の集合(k 個)
  局所頂点: key (globalIndex, slot) → local。positions / 属性を元からコピー、one-hot[k](k ≤ kMaterialOneHotLimit のとき。超えたら one-hot なし +
            groupsMaterialChannelDropped++)、lock[local] = lock[globalIndex]
  simplified_local = meshopt_simplifyWithAttributes(局所配列, 重み = [基本, (色), (UV1), 材質 w] × 尺度係数, lock, target, FLT_MAX, ErrorAbsolute | Permissive, &err)
  出力三角形 t: material(t) = MajorityMaterialSlot(slot(local0), slot(local1), slot(local2))、global index = key から
  (simplified, slotsOf) を同順で持つ
  PruneFreeComponents(simplified, slotsOf)                        // 並列配列も詰める
  if k ≥ 2: sloppy は使わない(groupsSloppySkippedMultiMaterial++) else 従来どおり
  discDeviation = DiscontinuityDeviation(入力の辺(uv0/color/uv1/material), 出力の辺(同))   // D2'。material は slotsOf で判定
  stepError = max(min(max(簡約, sloppy × 2), 辺の上限), pruneError, discDeviation)
  groupsMaterialVanished += (入力に有って出力に無い slot がある)
  newClusters = BuildAndEmit(simplified, slotsOf, groupCenter, groupRadius, groupError)   // 材質で分けない(1 回)
  record.members / generated / error / 球 は従来どおり

BuildAndEmit(indices, triangleSlots, …):
  meshlets = meshopt_buildMeshlets*(indices, …)                  // Greedy / Spatial / Flex 共通
  key 表: 順序付き 3 つ組 (a,b,c) → [三角形番号…](多重集合)
  for 各 meshlet:
    if kOptimizeClusters: meshopt_optimizeMeshletLevel(クラスタ全体)                     // 最初に最適化(三角形も頂点も並べ替わる)
    for 各出力三角形: (a,b,c) = 局所頂点 → 入力 index。key で引く(無ければ (b,c,a)、(c,a,b))。1 つ消費して slot を得る。引けなければ cook 失敗
    (三角形, slot, 範囲表) = BuildMeshletMaterialTable(三角形, slot)                     // slot で安定ソート → 範囲表 [{slot, first, count}](slot 昇順・連続)
    EmitMeshlet(meshlet, 並べ替え後の三角形, 範囲表):
      counts = v | t<<8 | (範囲数 == 1 ? slot : (0xFF00 | 範囲数))<<16     // slot > 0xFEFF / 範囲数 > 64 は cook 失敗
      meshletTriangles += 三角形語 × t、(範囲数 ≥ 2 なら)表の語 × 範囲数
    WorkCluster{indices(並べ替え後), triangleSlots(並べ替え後), meshletIndex, error}
  全入力三角形がちょうど 1 回消費されたことを確かめる(でなければ cook 失敗)

代用形状(BuildMeshStreamingLayout):
  for 根の切り口のクラスタ c: for 三角形 t: slot = c が印なら表から、でなければ slotField
                                subMesh = slot → 最小番号のサブメッシュ(逆引き表)。fallbackBySubMesh[subMesh] += 3 index
```

- 局所配列の費用: 今は呼び出しごとにメッシュ全頂点の配列を渡す(:1425 `mesh.vertices.size()`)。局所ならグループの頂点数で済む = cook 時間はむしろ下がる見込み(未計測)。
  局所にすると「グループが使わない複製」が入力から消え、upstream の分類がわずかに変わりうる(`MeshletBoundaryPricing.md` §4.2)。単一材質メッシュでも結果のバイト列が
  変わりうるので、A/B の順序は §5 のとおり(3a を先に単独で測る)。
- 段数の上限 `kMaxDagLevels = 12`(:56)と木の深さ 14 / 子 8 は変えない。メッシュ全体の DAG でも段数は「サブメッシュ間の最大」だったので増える向きではないが、
  断片化で 1 段のグループ数が増えると木の深さが 1 増えうる(超えると cook / ロードが明示的に失敗する。Venice の余裕は未計測 §7)。

### 3.2 シェーダ(擬似コード)

**解決関数(`MeshletGpuScene.slang`。:221 の直後)**

```slang
// counts の slot 欄(bits 16..31): < 0xFF00 = 単一材質の slot / >= 0xFF00 = 多材質(下位 8 bit = 範囲数)。cook 側 RenderMesh.h の定数と一致。
public static const uint kMeshletMultiMaterialTag = 0xFF00u;
public static const uint kMeshletMaxMaterialRanges = 64;
public bool MeshletIsMultiMaterial(uint4 header) { return (header.w >> 24) == 0xFFu; }
public uint MeshletMaterialRangeCount(uint4 header) { return MeshletIsMultiMaterial(header) ? ((header.w >> 16) & 0xFFu) : 1u; }
/** 単一材質クラスタの slot(印の付いた header で呼ばない = 呼び手は MeshletIsMultiMaterial で分岐した後だけ)。 */
public uint MeshletSingleMaterialSlot(uint4 header) { return header.w >> 16; }

public struct MeshletMaterialRange { public uint slot; public uint firstTriangle; public uint triangleCount; };

/** 範囲 r。単一材質は r = 0 が全三角形(表を読まない)。meshletData は呼び手のハンドル(MeshletData() / MeshletDataGroupUniform())。 */
public MeshletMaterialRange LoadMeshletMaterialRange(ByteAddressBuffer meshletData, uint trianglesOffsetBytes, uint4 header, uint r)
{
    MeshletMaterialRange range;
    if (!MeshletIsMultiMaterial(header))
    {
        range.slot = MeshletSingleMaterialSlot(header); range.firstTriangle = 0; range.triangleCount = MeshletTriangleCount(header);
        return range;
    }
    const uint word = meshletData.Load(trianglesOffsetBytes + (header.z + MeshletTriangleCount(header) + r) * 4);
    range.slot = word & 0xFFFFu; range.firstTriangle = (word >> 16) & 0xFFu; range.triangleCount = word >> 24;
    return range;
}

/** 三角形 → slot。単一材質なら追加ロード 0。多材質は Load4 で 4 範囲ずつ(範囲 ≤ 4 なら 1 ロード)。 */
public uint MeshletMaterialSlotOfTriangle(ByteAddressBuffer meshletData, uint trianglesOffsetBytes, uint4 header, uint triangleIndex)
{
    if (!MeshletIsMultiMaterial(header)) { return MeshletSingleMaterialSlot(header); }
    const uint count = (header.w >> 16) & 0xFFu;
    const uint tableBytes = trianglesOffsetBytes + (header.z + MeshletTriangleCount(header)) * 4;
    [loop] for (uint r = 0; r < count; r += 4)
    {
        const uint4 words = meshletData.Load4(tableBytes + r * 4);   // 表の末尾を超えた語は使わない(下の count のガード)
        [unroll] for (uint i = 0; i < 4; ++i)
        {
            const uint word = words[i];
            if (r + i < count && triangleIndex < ((word >> 16) & 0xFFu) + (word >> 24)) { return word & 0xFFFFu; }
        }
    }
    return 0; // cook / ロード検査が「範囲は全三角形を覆う」を保証するので到達しない
}

public uint2 LoadMeshletSlotRecordOfTriangle(uint slotsSrv, ByteAddressBuffer meshletData, MeshletInstanceRecord instance, uint4 header, uint triangleIndex)
{
    return LoadMeshletSlotRecord(slotsSrv, instance.slotTableOffset,
        MeshletMaterialSlotOfTriangle(meshletData, instance.trianglesOffsetBytes, header, triangleIndex));
}

/** クラスタのいずれかの範囲の slot に flag が立っているか(保守的。カリングの Masked → HW / TwoSided のコーン・統計)。単一材質 = 従来の 1 ロード。 */
public bool MeshletAnySlotHasBucketFlag(uint slotsSrv, ByteAddressBuffer meshletData, MeshletInstanceRecord instance, uint4 header, uint sceneHasFlag, uint flag)
{
    if (sceneHasFlag == 0) { return false; }
    const uint count = MeshletMaterialRangeCount(header);
    [loop] for (uint r = 0; r < count; ++r)
    {
        const MeshletMaterialRange range = LoadMeshletMaterialRange(meshletData, instance.trianglesOffsetBytes, header, r);
        if (MeshletSlotBucketHasFlag(LoadMeshletSlotRecord(slotsSrv, instance.slotTableOffset, range.slot).y, flag)) { return true; }
    }
    return false;
}
```

**HW MS の範囲単位(`VisBufferRaster.slang` 不透明 MS :111-127 / :147-159 の置き換え。Masked MS・影 MS も同形)**

```slang
const uint rangeCount = empty ? 0 : MeshletMaterialRangeCount(header);        // 単一材質 = 1
uint keptTriangles = 0;
uint2 keepMask = 0;                                                          // 64 bit(範囲 ≤ 64)
[loop] for (uint r = 0; r < rangeCount; ++r)                                  // グループ一様のスカラーループ
{
    const MeshletMaterialRange range = LoadMeshletMaterialRange(meshletData, instance.trianglesOffsetBytes, header, r);
    // hasMaskedBuckets == 0 && hasTwoSidedBuckets == 0 ならスロット表を読まない(今と同じ短絡)
    const uint bucketWord = needsSlot ? LoadMeshletSlotRecord(gVisBufferRaster.slotsSrv, instance.slotTableOffset, range.slot).y : 0;
    const bool masked = MeshletSlotBucketHasFlag(bucketWord, kMeshletSlotBucketMasked);
    const bool twoSided = MeshletSlotBucketHasFlag(bucketWord, kMeshletSlotBucketTwoSided);
    const bool keep = !skipSmall && !masked && (twoSided == (gVisBufferRaster.twoSidedPass != 0));   // Masked MS: bucket == maskedRasterBucket
    keepMask |= keep ? Bit64(r) : 0;
    keptTriangles += keep ? range.triangleCount : 0;
}
SetMeshOutputCounts(keptTriangles != 0 ? MeshletVertexCount(header) : 0, keptTriangles);   // 1 回だけ(今と同じ)
… 頂点は今どおり …
if (thread < keptTriangles)
{
    // スレッド → (範囲, 範囲内 index)。範囲を再走査(一様ループ。表の語は L1 にある)。単一材質 = 1 回で終わる
    uint base = 0; uint tri = 0; uint slotOfTri = 0;
    [loop] for (uint r = 0; r < rangeCount; ++r)
    {
        if (!TestBit64(keepMask, r)) { continue; }
        const MeshletMaterialRange range = LoadMeshletMaterialRange(meshletData, instance.trianglesOffsetBytes, header, r);
        if (thread < base + range.triangleCount) { tri = range.firstTriangle + (thread - base); slotOfTri = range.slot; break; }
        base += range.triangleCount;
    }
    outTriangles[thread] = LoadMeshletTriangle(meshletData, instance.trianglesOffsetBytes, header, tri, mirrored);
    primitive.payload = ((slot << 7) | tri) + 1;          // 元の三角形番号(形式不変)
    // Masked MS: primitive.paramOffsetBytes = LoadMeshletSlotRecord(…, slotOfTri).x(範囲ごと)
}
```

**影ビン(`MeshletShadowBin.slang` :59-100 / :147-163 / :185-215)**

```slang
// 要素 flat のビン集合を 1 つの関数で列挙する(Classify = 計数、Scatter = 書き込み。同じ列挙 = 集合が一致)。配列(uint[64])は持たない。
struct ElementBins { bool opaque0; bool opaque1; uint slot; uint rangeCount; … header / instance … };
ElementBins ClassifyElement(flat):
  … 可視リスト・インスタンス・header(今と同じ。:59-78)…
  for r in 0..rangeCount: rec = スロット表(range_r.slot)
    if !masked(rec) && !(opaqueHwOnly && SW 区画): twoSided(rec) ? opaque1 = true : opaque0 = true
bool MaskedBinOfRange(e, r, out bin):              // 範囲 r が Masked で、r より前の範囲に同じバケットが無いときだけ true(重複除去 = 配列なし。R ≤ 4 が普通)
  rec_r = スロット表(range_r.slot); if !masked(rec_r) return false
  for q in 0..r: if masked(rec_q) && bucket(rec_q) == bucket(rec_r) return false
  bin = bucket(rec_r) * kShadowBinRasterKinds; return bin < binCount
Classify: WaveReserve(opaque0, base); WaveReserve(opaque1, base + 1);   // 1 レーンが両方に入れる(早期 return を外す。全レーンが通る)
          for r in 0..rangeCount: if MaskedBinOfRange(e, r, bin): counters.InterlockedAdd(bin * 4, 1)
Reserve:  offset を累積(丸めない)。count' = min(count, binnedCapacity − min(offset, binnedCapacity)); ranges[bin] = {offset, count'}; args[bin] = count'
          counters[末尾 2 語] = {合計, 合計 > binnedCapacity ? 合計 − binnedCapacity : 0}   // 毎回書く(超過なしのフレームで 0 に戻す。ビン集合ごとの値 = stats の欄)
          frameAccum.InterlockedAdd(0, 合計); frameAccum.InterlockedAdd(4, 超過)             // フレーム共有の累積(2 語。R7)
Prepare:  フレームで最初のビン集合だけ frameAccum を 0 クリア(CPU がフレーム内の順番を知っている = AddBinPasses の呼び出し順)
Copy:     各ビン集合の pass の最後に frameAccum(2 語)を読み戻しリングの [frame % MaxFramesInFlight] へ CopyBuffer
          (frameAccum は同じ RG ハンドルを ReadWrite → CopySrc で宣言 = graph が順序を保つ。後の copy が前を上書きするので最後のビン集合の copy = フレームの合計)
Scatter:  position0 / position1 を同じ WaveReserve で取り、opaque0 && position0 < binnedCapacity なら binned[position0] = slot(opaque1 も同様。両方可)
          for r in 0..rangeCount: if MaskedBinOfRange(e, r, bin): counters.InterlockedAdd(bin * 4, 1, pos); if pos < binnedCapacity: binned[pos] = slot
```

各ビンの MS(`MeshletShadowRaster.slang` :137-146 / :216-222): 印の付いたクラスタだけ表とスロット表を読み、自分のビンの範囲(不透明ビン b: `!masked && twoSided == b`、
Masked ビン: `bucket == maskedShadowBucket`)だけを上の範囲単位で出す。単一材質クラスタはビンで決まっている片面 / 両面をスロット表を読まずに描く(今と同じ)。

**リゾルブ(`VisBufferResolveQuad.slang` :39-50)**: 最後の `LoadMeshletSlotRecord(slotsSrv, instance.slotTableOffset, MeshletMaterialSlot(header))` を
`LoadMeshletSlotRecordOfTriangle(slotsSrv, meshletData, instance, header, payload & 0x7F)` に。

## 4. テスト

### 4.1 変える既存テスト

| テスト | 今の固定内容 | 新しい検査 | わざと壊すと落ちる確かめ方 |
|---|---|---|---|
| `MeshletCookTest.KeepsMaterialSlotPartition` :266-296 | 全クラスタ slot ∈ {0, 3}・元頂点が自 slot の LOD0 頂点集合の内側 | `SlotOf` → 「三角形ごとの slot の列」(共有ヘルパ `TriangleSlotsOf(mesh, meshlet)` = 印なら表を復号)。(1) 全三角形の slot ∈ {subMeshes の slot}、(2) LOD0 クラスタは単一材質で自 slot の集合の内側(従来の検査)、(3) 印の付いたクラスタは F2 の不変条件(昇順・連続・全体を覆う・三角形が slot 順)、(4) **粗い段に印の付いたクラスタがある**(前提。無ければ多材質が作られていない)、(5) `materialAttributeWeight = 1e6` の cook で段 1 の全クラスタの元頂点が自 slot の集合の内側(横断の罰金が巨大 = 起きたら前提エラー) | 多数決を固定値 0 → (5)(段 1 に slot 3 の三角形が無い)。ソートを外す → (3)。表の `first` を 1 ずらす → (3)。印を出さない(全部 1 材質で発行)→ (4) |
| `MeshletCookTest.DagMetricsShowHealthyConvergenceOnDenseGrid` :662-685 | 「完全収束 = サブメッシュ数(2)」・根 ≤ 8 | 根 ≤ 8 は残し、2 サブメッシュの格子で根が 1〜2 を別に見る(§4.2 T4) | — |
| `MeshletCookTest.DagKeepsSplitMaterialBorderWatertight` :687-733 | 外周一致(説明文「サブメッシュ境界は位置で固定」) | 検査は不変(`CountDagGroupsWithBoundaryMismatch` は位置の外周だけ)。説明文を「境界は動き、クラスタは材質をまたぐが位置の外周は水密」に | 持ち越しを外す・`LockGroupBorders` の複製ロックを外す |
| `MeshletCookTest.DagLevelDiagnosticsMatchCookOutput` :2287-2293 | `lockedSubmeshBorder > 0 == expectSubmeshLock`(2 サブメッシュ格子で true) | 全体 DAG では `lockedSubmeshBorder == 0` かつ `materialBorderPositions > 0`。K9 の恒等式を足す。バイト一致(診断あり / なし)は不変 | 足し込みを 1 か所落とす |
| `MeshletCookTest.AccumulateMeshletBuildDiagnosticsCoversEveryField` | 全バイト | 欄の増減に追従 | — |
| `MeshletCookedAssetAudit.AllCookedMeshesSatisfyInvariants` :188-203 | `counts >> 16 ≤ maxSlot` | `ValidateMeshletMaterialTables`(F4 の関数そのもの)を非ページ化 / 根 / **全ページ**(cooked のページを読んで `ValidateMeshStreamingPage(…, maxSlot)`)/ スキンの本体と全離散 LOD に掛ける + `maxSlot < 0xFF00` を ASSERT(旧 cooked の互換の前提 = F1)。`DISABLED_SubmeshBoundaryShareOfRoots` :483 は参考値のまま | 検査関数を素通りにする(T10 が同じ関数を負例で見る) |
| `FoliageMeshletTest` :130 / :182 | `SlotOf == kLeafSlot` | `SlotOf` に「印が無い」の ASSERT を足す(集合体は従来経路 = K8) | 集合体を全体 DAG に通す → ASSERT |
| `MeshStreamingLayoutTest.FallbackIsAValidCutOfTheDag` :251-304 | 三角形数 × 3 = 代用形状の index 数・切り口の DP | 不変 + 「各サブメッシュの代用範囲の三角形は全部その slot」(代用形状の index 列から cook の `meshletTriangles` と表で逆引き)。空の代用範囲を許す期待を明記 | 逆引きを「先頭範囲のサブメッシュ」に戻す → 落ちる |
| `MeshletVisBufferTest` の 9 本(§1.2 T6) | 1 サブメッシュ slot 0 | 不変(単一材質の経路は今と同じ結果)。多材質は §4.2 の新テストで見る | — |

### 4.2 新しいテスト

| 名前(案) | 内容 | わざと壊す |
|---|---|---|
| T1 `MeshletCookTest.MaterialTableSortsAndCoversTriangles` | **純関数** `BuildMeshletMaterialTable`(K6)を手書き入力で直接: 三角形 8 本・slot `[3,0,3,1,0,0,3,1]` → 出力の三角形は slot 昇順で**安定**(同じ slot の相対順が入力のまま)、表 = {0:0..3}{1:3..5}{3:5..8}(昇順・連続・Σ = 8)、並べ替え後の slot 列が表と一致、1 材質なら表なし。正解は入力(簡約直後の三角形 / slot 列)から**テストが自前で計算**する(LOD0 との位置比較ではない = 簡約で材質境界が動いても正解が一意)。加えて cook 経由(64×64 の 2 サブメッシュ格子 slot 0 / 3): 印の付いた全クラスタで F2 の不変条件・`rangeCount` ∈ [2, 64]・三角形が slot 順・復号した slot ∈ {0, 3}。前提: 印の付いたクラスタ ≥ 1 | 安定ソートを不安定にする(同 slot の順が変わる)/ 表の count を 1 ずらす / 印の範囲数を 1 ずらす / 1 材質で表を出す |
| T2 `MeshletCookTest.TriangleIdentityLookupRules` | 同一性の引き(K5)を**純関数**(`TriangleIdentityIndex`: 登録 → 引いて消費)で直接: 入力 = 三角形 (a,b,c)、同じ三角形がもう 1 回(多重集合)、鏡映 (a,c,b)。(1) (a,b,c) を引く → 当たり・1 消費、(2) 巡回 (b,c,a) を引く → 当たり(2 個目を消費)、(3) 3 回目の (a,b,c) → **失敗**(消費し尽くし)、(4) (a,c,b) を引く → 鏡映の登録を消費し、(5) 鏡映が無い三角形 (d,e,f) に対する (d,f,e) → **失敗**(鏡映は引かない)。加えて実機の確定: `meshopt_buildMeshlets` / `Spatial` の出力(表裏を重ねた板 + 重複三角形の入力)で全入力がちょうど 1 回消費される(角の順の前提を実機で確かめる) | 巡回の引きを外す → (2) が落ちる。鏡映も引く → (5) が通ってしまう = 落ちる。消費の計数を外す → (3) |
| T3 `MeshletCookTest.MajorityMaterialSlotRules` | `MajorityMaterialSlot(a, b, c)`: (0,0,0)→0、(0,0,3)→0、(3,0,3)→3、(0,3,3)→3、(1,2,3)→1、(2,1,3)→1、(5,5,2)→5 | 固定値・反転・最大を返す |
| T4 `MeshletCookTest.WholeMeshDagRootsBelowSubmeshCount` | 2 サブメッシュの起伏格子で根 ≤ 2、最深段のグループの members が両 slot の三角形を含む | 境界を Lock に戻す → 根 ≥ 2 かつ最深段が単一 slot |
| T5 `MeshletCookTest.MaterialBorderMovesAndSmallRegionVanishes` | 64×64 の格子で slot 1 を 6×6 セルの小領域。(a) 全段で外周一致、(b) 粗い段に印の付いたクラスタがあり、その slot 1 の範囲の三角形は LOD0 の slot 1 の領域の近く(帯 = その段の最長辺 × 2。fixture の実測で決めて記録)、(c) ある段から slot 1 の三角形が 0 になり、その段の `stepError ≥ members 時点の材質境界の成分の半径 × 0.9`(テストが自前で測る)、(d) 根 1〜2 | 多数決を固定 0 → (b)。`kMeshDiscontinuityMaterial` を D2' から外す → (c)。全体 DAG をサブメッシュごとに戻す → (c)(d) |
| T6 `MeshletCookTest.AggregateAndQuadricKeepLegacySubmeshDag` | `aggregateGeometry` / `quadricSimplify` で 2 サブメッシュを cook し、印が出ず従来の `KeepsMaterialSlotPartition` の検査 + 外周一致 | 従来経路の分岐を外す |
| T7 `MeshletCookTest.CookFailsOnSlotOverflowAndTooManyRanges` | slot 0xFF00 のサブメッシュ → `BuildMeshlets` が失敗(戻り値 / outError)。65 slot を 1 クラスタに詰めた手書きの index 列(K6 を公開関数で)→ 失敗 | 飽和に戻す / 上限を外す |
| T8 `MeshStreamingLayoutTest.FallbackSplitsTrianglesBySlot` | 2 サブメッシュのページ化 fixture で、代用形状の各サブメッシュ範囲の三角形が全部その slot(三角形ごとに表で逆引き) | 逆引きをクラスタ単位に戻す |
| T9 `MeshStreamingLayoutTest.PageCarriesMaterialTable` | 印の付いたクラスタがページに入る fixture で、`ValidateMeshStreamingPage` が通り、ページの語数 = Σ(三角形 + 範囲)、ヘッダの `triangleOffset` の後ろに表がある。`PatchMeshStreamingPageForSlot` 後も表の位置が追従 | `Add` の表コピーを外す → 検査が落ちる |
| T10a `MeshletCookTest.ReaderRejectsBrokenMaterialTable`(F4-1 + F3 のヘッダ検査) | cooked を書いてから (a) 表の slot を maxSlot+1 に、(b) `first` を 1 ずらす、(c) Σcount ≠ triCount、(d) 範囲数の印を 65 に、(e) 単一材質の slot を maxSlot+1 に、(f) 旧 cooked 相当 = 印なしの slot を 0xFF02 に書き換えて `ReadMeshAsset*` が拒む(非ページ化 + ページ化の**根のクラスタ**)。加えてページ化で**ページの末尾のクラスタ**に (d) と (f)(= 表が区画の外に出る)を入れ、`ReadMeshAsset*` が**ヘッダの範囲検査だけで**拒む(F3) | 検査を外す |
| T10b `MeshStreamingLayoutTest.PageImportRejectsBrokenMaterialTable`(F4-3) | ページ化 fixture で**ページの中**の印の付いたクラスタの表を、**ヘッダの範囲検査を通る形で**壊す = (a) slot を maxSlot+1、(b) `first` を 1 ずらす、(c) Σcount ≠ triCount(語数は変えない)→ `ReadMeshAsset*` は通る(ヘッダの範囲は正しい)が、`ValidateMeshStreamingPage(page, bytes, headers, maxSlot)` が false。`MeshStreamerTest` 相当で壊れたページを供給 → 常駐にならず(`loadedBytes` 空)、Error ログが 1 回出る(`MeshStreamer.cpp` :566-571 の経路) | 検査を外す / maxSlot を渡さない |
| T10c `SkinnedMeshCookTest.ReaderRejectsBrokenMaterialTable`(F4-2) | スキンの cooked(本体 + 離散 LOD 1 段)の表を壊して `ReadSkinnedMeshAsset` が拒む(本体・LOD の両方で) | 検査を外す |
| T11 GPU `MeshletVisBufferTest.MultiMaterialClusterRastersEachRangeOnce`(§4.3 の手書き fixture) | 1 クラスタ = 3 範囲 {slot 0 不透明片面, slot 1 Masked(`TestHalfMaskMaterial` :305-331), slot 2 両面}。(a) 不透明 + 両面 + Masked の dispatch 後、画素ごとの payload の三角形番号が範囲の三角形と一致し、各範囲の画素数が「3 サブメッシュを別クラスタにした fixture」の画素数と一致、(b) 裏向きで両面の範囲だけ描かれる、(c) Masked の範囲は uv.x ≥ 0.5 が抜ける | 範囲の採否を反転 / payload を詰めた番号にする / 表の count を 1 ずらす |
| T12 GPU `SwRasterMatchesHwRasterOnMultiMaterialCluster` | (a) 同 fixture(Masked なし版 = 2 範囲)を SW に回し HW とバイト一致。`twoSided` が三角形ごとに効く。(b) **全 SW モード**(`VisBufferSwRasterPass::AddPass` = `useSlotClass = false` + `AddMaskedPass`)で 3 範囲版(Masked 入り)を描き、不透明 + 両面の範囲は SW が、Masked の範囲は追記の HW が描いて、ハイブリッド(全部 HW)の結果と画素一致(穴なし) | (a) SW の `twoSided` をクラスタ一様に戻す。(b) SW の Masked をクラスタ単位の return に戻す → 不透明の範囲が消える |
| T13 GPU `MeshletCullTreatsAnyMaskedRangeAsHw` | Masked を含むクラスタが `slotClass` で HW、裏向きコーンで両面を含むクラスタが残る | 「いずれか」を「先頭範囲」に |
| T14 GPU `ShadowOpaqueBinsMatchWholeListDispatch`(:6491 の拡張)+ `MeshletShadowMaskedDrawsByBucketOnly`(:6279) | 多重所属の計数: 片面の範囲を持つ要素は片面ビンにちょうど 1 回、両面は両面ビンに 1 回、Masked はそのバケットのビンに 1 回、持たないビンには 0 回(同じバケットの 2 範囲でも 1 回)。深度はビン無しの全体起動(範囲単位)とバイト一致 | 早期 return を戻す(両方に入れない)/ 重複除去を外す(2 回入る) |
| T14b GPU `ShadowBinOverflowIsCountedAndGuarded` | `kShadowBinMembershipBudget` 相当の容量をテストから小さく与え(所属リストの要素数を可視数 × 1 に)、3 範囲クラスタを可視数いっぱい並べて延べ所属 > 容量にする。期待: `shadowBinOverflow` = 延べ − 容量(ちょうど)、各ビンの `ranges.count` の和 ≤ 容量、`args` も丸めた数、Scatter の範囲外書きなし(`ValidationLevel::Full` = GBV で実行)。**`stats.Meshlet = 0` のまま**、`MaxFramesInFlight` フレーム後に警告ログが 1 回出る(ログの捕捉で検査。2 フレーム目は出ない)。続けて**同じ graph のバッファで**超過しない配置を描き、`shadowBinOverflow` が 0 に戻り結果が T14 と一致。**複数のビン集合**: 同じフレームで集合 A(超過)→ 集合 B(超過なし)の順に `AddBinPasses` を 2 回積み、読み戻した合計 = A + B の延べ・超過 = A の超過(B の 0 で上書きされない)、警告が出る | Scatter のガードを外す → GBV が範囲外書きを出す。Reserve の丸めを外す → args が容量を超える。Reserve の「毎回書く」を「超過時だけ」に戻す → 2 回目の 0 が落ちる。読み戻しを stats に依存させる → 警告ログが落ちる。累積の `InterlockedAdd` を集合ごとの値の copy に戻す → A + B の検査が落ちる |
| T15 GPU `ResolvePicksTriangleSlotInMultiMaterialCluster` | 同 fixture で G-Buffer のベースカラーが範囲の境で変わり、分類 CS のバケットが画素の slot | リゾルブをクラスタの slot に戻す |
| T16 GPU `HierarchyCullMatchesFlatCull` 系(:7194 / :7661 / :7824)を 2 サブメッシュの cook 資産で | 材質をまたぐグループを持つ cook で木 = 平らの一致 | — |

### 4.3 GPU fixture(共有)

- **手書き(決定的)**: `MakeThreeRangeQuad()` = 1 枚の板(x で 3 分割、各 2 三角形)を `BuildMeshlets` を通さず `RenderMeshData` に直書き: 1 クラスタ・`counts` の印(範囲 3)・
  三角形を slot 順に並べ、表 {0, 0, 2} {1, 2, 2} {2, 4, 2} を `meshletTriangles` の末尾に置く。`subMeshes` は 3 つ(slot 0 / 1 / 2。LOD0 の index 範囲は RT / uvDensity 用)。
  材質: slot 0 = 不透明片面、slot 1 = `TestHalfMaskMaterial`、slot 2 = 両面。T11〜T15 が共有する。
- **cook 経由**: `MakeGridMesh` の 2 サブメッシュ版(T1 / T4 / T16)。粗い段に印の付いたクラスタが出る(前提として ASSERT)。
- 「わざと壊すと落ちる」は実装時に全部実行して記録する(`MeshletRevision.md` A4 :237-238 と同じ形で本書 §4 に追記)。

## 5. 計測の手順

前提は `MeshletBoundaryPricing.md` §6 と同じ(他の GPU アプリを閉じる・cook 先の空き・meshoptimizer 1.3 固定・Profile の cook ツール・窓なしの
`dotnet zen.dll cook <レベル> --runtime --closure`)。計測スクリプトの取り込み先(`Engine/Tools/MeshletBench/` 案)はユーザー判断(§7)。
**基準 = 段階 1 の結果**(同書 §9 に段階 1 の実装ワークフローが追記する。本書執筆時点では未記入。無ければ段階 1 の cook を A として自分で測る)。

1. **再 cook**: メッシュ全部 + マテリアル全部(§2.1)。再 cook の前に `Samples/<Project>/Intermediate/Cooked` を退避(A = 段階 1)、再 cook(B = 段階 3)。
   A/B はフォルダの差し替えで切り替え、実行時ログの `予約 capacity=` で**どの cook が使われたか**を毎回確かめる(`meshlet-dag-floor` の罠)。
2. **cook 診断**(`Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=MeshletCookedAssetAudit.DISABLED_DagLevelStatistics*`): 段ごとの stall・
   `positions lock`(`submesh%` が 0 になる)・`material%`・`stepErr` の内訳(`disc`)・`clustersPartial`・根の数、K9 の新しい欄(`groupsMultiMaterial` /
   `groupsMaterialChannelDropped` / `groupsSloppySkippedMultiMaterial` / `clustersMultiMaterial` / `materialRangeHistogram` / `materialRangeCountMax` / `groupMaterialCountMax`)。
   **最初に見る数字**: 1 クラスタの範囲数の分布(上限 64 の余裕)、k の分布(one-hot の上限 21 の余裕)、多材質クラスタの割合(リゾルブ・影の追加ロードの母数)。
3. **t_sweep 交互**(`r.VisBuffer.LodPixelError` 0.5 / 1 / 2 / 4、A と B を交互): 主ビューのクラスタ / 三角形、`stats.Meshlet` の根の内訳と `multiMaterialClusters`、
   影の `shadowBinMembership` / `shadowBinOverflow`(0 であること。予算 2 の余裕)、GPU 時間。
   **生成 DXIL の確認**(1 回): リゾルブ / 分類 CS でレコード +64 の `Load4` が `MeshletIsMultiMaterial` の分岐の中にあること(単一材質の画素 +0 の前提。R9)、
   不透明 MS の表の読みが ≤ 4 範囲で `Load4` 1 回であること(R3)。外れていたら直してから計測する。
4. **参照との差分画素**: 参照 = 同じ cook の T = 0.125。`img_diff_align.py`(水面 y ≥ 560 を除く、>8 / >32 の画素数)。床 = 同じ cook を 2 回撮った差。地形レベルは `r.AA 0`。
   **参照の同等性を先に**: A(T = 0.125)と B(T = 0.125)の差が床の範囲であること。超えるなら共通参照 = A(T = 0.125)に対する B(T = 1)の差を画質条件にする。
5. **c01 の交互 A/B(採否の本体)**: ABBA 4 往復、`[GpuFrame]` の区間中央値。`zen_perf.py` でパスごとの内訳(cull / VisBuffer / リゾルブ / 影)。階層カリングは既定と 0 の両方。
   リゾルブと影の内訳は「多材質クラスタの割合」と並べて読む(追加ロードの実効費用)。
6. **RenderChecks**: `.\Verify.ps1 -SkipTests -RenderChecks`(`gpu-validation` を含む = スロット表の範囲外読みは GBV が拾う)。`mesh-streaming`(レガシー = 代用形状 vs
   メッシュレット)は代用形状の分け方が変わるので差として出うる。Golden が変わるなら差分画像を添えてユーザー承認。しきい値は緩めない。
7. **全テスト**: `.\Verify.ps1`。

順序: **形式 + ロード検査 + 解決関数 + 全ラスタ / 影 / リゾルブの変更を先に入れ、cook は印を出さないまま**(= 単一材質の経路が今とバイト一致・画像一致することを 1〜7 で
確かめる。中立でなければシェーダ側の退行)→ **3a**(全体 DAG・粗い段だけ多材質・LOD0 はサブメッシュごと)→ 1〜7 → **3b**(`lod0WholeMesh`。Greedy / Spatial 両方で
`clustersPartial` を見る)→ `materialAttributeWeight` 0 / 0.25 / 0.5 / 1.0 → `kOptimizeClusters`(最適化 → ソートの順。頂点キャッシュ効率が範囲で落ちるかを見る)。
各段で効かない・悪化するものは戻して理由を書く。

## 6. 見込み(推定)とやらないこと

- **見込み**: 段階 1 で継ぎ目の固定(深い段の固定位置の 5〜9 割)が消え、本書でサブメッシュ境界の固定(上位 12 の L8〜L9 で 2〜3 割、全体で 1 割強。
  `MeshletBoundaryPricing.md` §1.1)が消える = 全体 DAG の経路では**全段で固定される位置が無くなる**(テストの `pinnedVertexLock` を除く)。根は 1 本の木へ縮む方向
  (plain の根の三角形の 29% が境界に触れていた `MeshletCookQuality.md` §8)。段階 2(1 材質クラスタを保つ)より有利な点: 親を材質で分けないので断片化
  (`clustersPartial` の増)が出ず、簡約の制約も増えない([K21] p.136 の論点)。
  GPU 壁時計: 根(c01 主ビューの 1〜2%)とカリングの分だけ下がる方向。追加ロード(多材質クラスタの画素 +2 ロード = レコード +64 と表。R9・影ビンの多重所属)は
  多材質クラスタの割合次第(未計測)。
  単一材質の経路は今とバイト一致なので、Sponza のような 1 材質メッシュの多い場面では中立。
- **副作用**: 小さな材質領域は粗い段で隣の材質に吸収されて消える(D8'' と同じ。誤差は D2' の material 種が受ける)。sloppy の退避が多材質グループで使えない
  (L11 の退避が減る = 深い段の根が少し増える可能性)。cook 時間は局所配列で下がる側と、同一性の引き・ソート・one-hot で上がる側(未計測)。
- **やらないこと**: 段階 2 の D8(親を材質で分ける)、LOD0 の多材質化を既定にすること(3b は A/B だけ)、Masked の SW ラスタ分担(C4)、ヘッダ 48 B 化、別区画 + レコード
  byte 76(B 案)、集合体・QEM opt-in への適用、頂点を足す設計、縮退 / `SV_CullPrimitive` / プレフィックス和の MS、(要素, 範囲) を影ビンの要素にする案、
  Golden の自動更新、`meshopt_simplifyWithUpdate` との同時実施。

## 7. 未確認・ユーザー判断

**未確認(実装・計測で確定する)**
- `meshopt_buildMeshlets*` が出力三角形の角の順を保つか(ヘッダ :700-716 に記載なし。実装はリポジトリに無い = `Engine/Thirdparty/meshoptimizer` は include と lib だけ)。
  レビュー(Codex 1 巡目)は上流 v1.3 `clusterizer.cpp` を参照して「入力順の 3 頂点を局所番号に置き換えて出力 = 保つ」と述べたが、本書の執筆者は確認していない。
  K5 は巡回 3 通りの引き + 全消費でなければ cook 失敗で実機確定する(T2 の実機側)。`meshopt_optimizeMeshletLevel` は三角形も頂点も並べ替え、レベル ≥ 1 は角を回す
  (:772-782)ので、引きは最適化の**後**(K5 / K6)。
- `kShadowBinMembershipBudget = 2` の余裕(実アセットで分類をまたぐ多材質クラスタの割合 = §5 の `shadowBinMembership` / `shadowBinOverflow`)。丸め + ガード + 通知は
  安全性であって「収まる保証」ではない。
- 実アセットの cooked の `maxSlot` が全部 0xFF00 未満か(永続 slot は再 import で増えうる = 構造からは言えない。cooked 監査で確定。F1)。
- リゾルブ / 分類 CS の生成 DXIL で、レコード +64 の `Load4` が `MeshletIsMultiMaterial` の分岐の中に留まるか(単一材質の画素 +0 の前提)。
- Greedy(`meshopt_buildMeshlets`)が index で分かれた材質境界(UV / 法線差で頂点が別)をまたぐか = 3b の効果が Greedy で出るか。Spatial は位置の二分割なので自然にまたぐ。
- 実アセット(Venice / Sponza / Bistro)の 1 クラスタの範囲数の分布(上限 64)、グループの slot 数 k の分布(one-hot の上限 21。超える頻度 = `groupsMaterialChannelDropped`)、
  多材質クラスタの割合(リゾルブ・影の追加ロードの実効費用)。cook 診断の欄(K9)で最初に測る。
- sloppy を 2 材質以上のグループで落とすことの損(段階 3 では境界グループが全部該当。L11 だけなら小)。
- 局所配列(グループの頂点だけ)にしたときの cook 時間と、Permissive の分類の差(グループが使わない複製が入力から消える)。
- 木の深さ上限 14 に対する Venice の最深段の余裕(断片化で増えうる)。
- D3D12 で有効な index バッファ + `IndexCount 0` の BLAS ジオメトリ(空の代用範囲。`MeshletBoundaryPricing.md` §8 からの持ち越し。段階 3 で新たに増えない)。
- [K21] p.136 の 32 bit 表のビット配分(記憶ベース)と、材質を属性の二次形式に入れているか(one-hot の有無は `materialAttributeWeight = 0` で測る)。
- `SV_CullPrimitive` の Slang → DXIL 対応(採用案 (c) には不要)。
- `BuildMeshlets.cpp` / `RenderMesh.h` / `MeshletCookTest.cpp` は別ワークフローが編集中 = 本書の行番号は実装時にずれる。`MeshletBoundaryPricing.md` 段階 2 の文の
  差し替え(§2.4 末尾)も同書が編集中のため本書では書いていない。
- `meshletTriangles.size()` を三角形数として読む診断(`DISABLED_CookedMeshStatistics` など)が無いか(F2 で表の語が混ざる)。実装時に grep。

**ユーザー判断**
1. 形式 A(範囲表を三角形区画の末尾に置く。product / 根ブロック / レコード / ローダ不変)の採用。B(別区画 + レコード byte 76。ランタイム調査の案)は退けた(§2.1 の比較)。
2. 再 cook の時間(全メッシュ + 全マテリアル + MaterialInstance)を許容するか。Sandbox / Venice / Sponza / Bistro の全部。
3. RenderCheck の Golden の更新(DAG の切り口と代用形状の分け方が変わる = 差は出る前提。差分画像を添えて承認)。
4. 計測スクリプトの取り込み先(`Engine/Tools/MeshletBench/` 案。`MeshletBoundaryPricing.md` §8 と同じ)。
5. 3b(LOD0 もメッシュ全体)を既定にするか(A/B の結果を見てから。本書の既定は 3a)。
6. `MeshletBoundaryPricing.md` 段階 2 の文を本書へ差し替える時期(同書の段階 1 の実装が終わってから)。

## 8. 工数(目安。日の粗さ)

| 範囲 | 内容 | 目安 |
|---|---|---|
| 形式 + 読み書き + 検査 | F1〜F4(`RenderMesh.h` の定数と pack / unpack、`EmitMeshlet` の表の書き出し、`ClusterSection::Add`、`ValidateMeshletMaterialTables` を 3 つの読み手(`RenderMesh.cpp` / `SkinnedMesh.cpp` / `ValidateMeshStreamingPage` + `MeshStreamer`)と cook のページ検査と cooked 監査に) | 2 |
| cook | K1 全体 DAG、K3 局所配列 + one-hot + 多数決、K4 prune の並列配列 / sloppy の除外 / D2' の material 種、K5 同一性の引き、K6 ソートと表、K7 代用形状と `meshletSubMesh` 廃止、K8 従来経路の分岐、K9 診断、K10 失敗条件 | 4〜5 |
| シェーダ | R1 解決関数 0.5 / R3・R4 不透明・Masked MS 1〜1.5 / R5 SW(主ビュー・影。三角形ごとの Masked / 両面)0.5 / R6 カリング 0.25 / R7・R8 影(ビン多重所属・所属リストの容量と超過の計数・共有・Masked・SW)2.5 / R9 リゾルブ + 分類 0.25 / R10 デバッグ + 統計 0.5 | 5.5〜6.5 |
| テスト | §4.1 の書き換え 1、§4.2 の cook 側(T1〜T10c)2、GPU fixture と T11〜T16(全 SW モード・ビンの超過を含む)2 | 5 |
| 再 cook + 検証 | 全メッシュ + 全マテリアル再 cook、`.\Verify.ps1`、`-RenderChecks`(`gpu-validation`)、§5 の 1〜7 を「印なし → 3a → 3b → 重み」で | 2 |
| 合計 | | **18〜21 日**(`MeshletBoundaryPricing.md` 付録 A の 8〜12 日、ランタイム調査の 12〜15 日より増: cook 側の同一性の引き・局所配列・診断・失敗条件と、テスト(3 つの読み手の拒否・ページの表・影の多重所属と容量・全 SW モード)を含めた) |

## 9. 実装の記録(2026-10-31・3a)

入ったもの(形式・cook・ランタイム・テスト)。行番号は書かない(別ワークフローの編集でずれる)。

- **形式(F1〜F4)**: `RenderMesh.h` に `kMeshletMultiMaterialTag` / `kMeshletMaxMaterialSlot` / `kMeshletMaxMaterialRanges`、範囲の pack / unpack、
  `MeshletIsMultiMaterial` / `MeshletMaterialTableWords` / `MeshletSingleMaterialSlot`、純関数 `BuildMeshletMaterialTable`(安定ソート + 範囲表)、
  `MeshletTriangleIdentityIndex`(K5 の引き)、`ValidateMeshletMaterialTables`(F4)。読み手 3 つ(`ReadMeshAsset*` の非ページ化と根、
  `ReadSkinnedMeshAsset` の本体と全離散 LOD、`ValidateMeshStreamingPage(…, maxSlot)` = ページ導入。`MeshStreamer` が maxSlot を持つ)と、
  cook のページ書き出し直後(`BuildMeshStreamingLayout`)に同じ検査。`EmitMeshlet` の黙った slot の飽和は削除(slot > 0xFEFF は
  `RemapMaterialSlots` が cook 失敗・`BuildMeshlets` はメッシュレットを作らず stderr)。product の欄は足していない。
- **cook(K1〜K8)**: `MeshletBuildOptions::wholeMeshDag`(既定 true。変種の印 `SD` = false)。全体 DAG = 全サブメッシュの LOD0 クラスタを 1 つの段で
  始め、`BuildCrossSubmeshLock` は従来経路だけ。`WorkCluster::triangleSlots` を段から段へ運ぶ。`meshletSubMesh` は廃止(代用形状は三角形ごとの slot →
  その slot を持つ最小番号のサブメッシュ)。従来経路 = 集合体・QEM・**Hoppe・段の差し替え(levelOverrideFile)**・`wholeMeshDag = false`。
- **ランタイム(R1〜R10)**: `MeshletGpuScene.slang` に解決関数(`LoadMeshletMaterialRange` / `MeshletMaterialSlotOfTriangle` /
  `LoadMeshletSlotRecordOfTriangle` / `MeshletAnySlotIsMasked` / `MeshletAnySlotIsTwoSided` / `MeshletTriangleBucketWord` / 範囲の選択
  `MeshletRangeSelection` + `MeshletSelectedTriangle`)。旧 `MeshletMaterialSlot` / `MeshletSlotIsMasked` / `MeshletSlotIsTwoSided` は削除(呼び手は全部差し替え)。
  HW の不透明・Masked MS と影の共有・Masked MS は範囲単位(R3 (c))、主ビュー / 影の SW ラスタ(1 クラスタ版と wave 詰め版)は三角形ごとの Masked / 両面
  (wave 演算の前に分岐を作らないよう、描かない三角形は掛け算で scanline の判定から外し、wave 演算の後で飛ばす)、カリングは「いずれかの範囲」、
  影ビンは多重所属(所属リスト = 可視数 × 2・超過は丸めて末尾 2 語に数える)、リゾルブ・デバッグ表示は画素の三角形の slot、統計は Masked の範囲の三角形数。

**設計からの差(理由つき)**

| 設計 | 実装 | 理由 |
|---|---|---|
| K3: グループ局所の配列 `(globalIndex, slot)` → 局所頂点・one-hot k 成分 | 全頂点で 1 つの配列 `MaterialSimplifyAttributes` に「slot を単位球の点(フィボナッチ球)へ写した 3 成分」を足す(頂点の値 = その頂点を使う LOD0 の三角形の点の平均)。2 材質以上のグループの**通常簡約だけ**に使う(1 材質のグループの簡約の入力は従来と同じ) | 簡約の経路(通常・頂点を動かす・属性の取り直し・sloppy)を全部局所配列に作り直さずに済む。属性の数がメッシュの材質数に依らず 3(上限 32 に当たらない = `groupsMaterialChannelDropped` が要らない)。境界の頂点の値が段で更新されない(LOD0 の所属のまま)近似。重み = `materialAttributeWeight`(既定 0.5 で入れ、c01 の掃引の結果で 0 に変えた。§9.1) |
| K3: 出力三角形の材質 = 3 局所頂点の slot の多数決 | 角ごとの候補 = 入力(グループの子の三角形)でその頂点を使う三角形の slot の集合(無ければ取り直しの複製元、次に位置の代表)を数え、最多(同数は小さい方)。候補が無ければグループで最多の slot(`AssignSimplifiedTriangleSlots`) | 頂点がサブメッシュ間で index を共有する(取り込みの溶接で全属性一致)境界でも決まる。頂点を足す簡約(取り直し・頂点を動かす)の出力にも同じ関数で付けられる |
| K4: 2 材質以上のグループは sloppy を使わない | 使う | 出力の角は既存の頂点 = 上の多数決で材質が決まる |
| K4: D2' に `kMeshDiscontinuityMaterial` | 未実装 | cook の既定は D2' Off(§9.7)。opt-in で材質境界のずれを測るなら足す |
| K8: Hoppe は全体 DAG | 従来経路 | opt-in の実験経路。足した頂点の扱いを確かめていない |
| R7: 超過を読み戻して警告ログ 1 回 | カウンタの末尾 2 語に毎回書くまで(読み戻し・警告は未実装) | 予算 2 で超えるのは分類をまたぐ多材質クラスタが可視数の半分を超えるときだけ。計測(§5)で `shadowBinMembership` を見てから |
| K9: 診断の欄 11 個 | `groupsMultiMaterial` / `clustersMultiMaterial` / `emittedMaterialRanges` の 3 つ | 最初に見る数(多材質の割合・範囲数)だけ |
| §4.2 T5 / T7 / T10a〜c / T13〜T16 | 未実装(下の「テスト」以外) | 3a の最初の一式に絞った。読み手の拒否は純関数(`ValidateMeshletMaterialTables`)とページ導入で見ている |

**テスト(2026-10-31 に足した / 変えた)**: `MeshletCookTest.KeepsMaterialSlotPartition`(書き換え)/ `MaterialTableSortsAndCoversTriangles` /
`TriangleIdentityLookupRules` / `WholeMeshDagRootsBelowSubmeshCount` / `AggregateAndQuadricKeepLegacySubmeshDag` / `MaterialTableValidationRejectsBrokenTables`、
`DagLevelDiagnosticsMatchCookOutput`(格子でサブメッシュ境界を固定しない)、`MeshStreamingLayoutTest.FallbackSplitsTrianglesBySlot` / `PageCarriesMaterialTable`、
`MeshletVisBufferGbvTest.MultiMaterialClusterRastersEachRangeOnce`(手書きの 3 範囲クラスタ = HW の不透明・両面・Masked と全 SW ラスタ、正面と裏)、
`MeshletCookedAssetAudit`(cooked 全件に `ValidateMeshletMaterialTables` と slot < 0xFF00)。

**検証(2026-10-31)**: Debug / Profile ビルド、全テスト(`Verify.ps1 -SkipRegen -SkipPresubmit`、25 exe・失敗 0)。RenderCheck は RenderCheck が使う
27 レベルを今の cook ツールで cook し直して 8 シナリオ PASS。`distant-shadows` だけ一括実行で「2 回撮りの不一致 0.339%」の INVALID になったが、単独 4 回は全 PASS
(10-07 / 10-13 にも同じ症状の記録がある既知の間欠。本書の変更とは無関係と判断)。今の RenderCheck に Golden 画像は無い(条件間の比較だけ)。

### 9.1 c01 の計測(2026-10-31・3a。採否の条件を満たさない)

条件: 同じ cook ツール(Profile、`meshCookToolStamp` ss:B6D81C76…)で c01 の閉包(1,335 資産)を 2 通り cook。A = 変種 `SD`(サブメッシュごとの DAG)、
B = 既定(全体 DAG)。置き場は `E:/Temp/tb/c01/MM_A|MM_B`(運用中の Cooked は触らない)。両方が同じシェーダ(本書のランタイム変更入り)で動くので、差は DAG の作り方だけ。
Profile の Zen-Entry、`--cooked-dir`、1920x1080、`r.AA 0`・`r.Streaming.PoolSizeMB 512`・固定の時間刻み、カメラ c01_canal_ew。A と B で product 261 個・cas 277 個が違う。

| | A(サブメッシュごと) | B(全体 DAG) | 差 |
|---|---|---|---|
| `[GpuFrame]` 中央値(ABBA 4 往復、700 フレーム、ウォームアップ 2 区間を捨てた n 32)| 11.831(11.803..11.894) | 11.962(11.887..12.003) | **+0.131 ms(+1.1%)**。run ごとの中央値は A ≤ 11.886、B ≥ 11.897 で重ならない |
| `予約 capacity=` | 5,338,370 | 5,335,141 | |
| 主ビューのクラスタ / 三角形 | 34,993 / 3,365,963 | 34,757 / 3,347,106 | −0.7% / −0.6% |
| 主ビューの根のクラスタ | 465 | 92 | −80% |
| 主ビューの Masked クラスタ(いずれかの範囲が Masked)| 9,486 | 9,592 | +1.1% |
| 影 cascade1 / 2 / 3 のクラスタ | 23,580 / 46,323 / 42,200 | 23,549 / 45,307 / 40,929 | −0.1% / −2.2% / −3.0% |
| 影 cascade1 の Masked クラスタ | 7,090 | 7,201 | +1.6% |
| 画質: 参照(同じ cook の T = 0.125)から外れた画素 > 8(最終色 / 法線ビュー、水面 y ≥ 560 を除く)| 24,987 / 33,692 | 26,396 / 34,203 | **+5.6% / +1.5%** |

- 床: 同じ cook を 2 回撮った差は 0 画素(完全に決定的)。参照どうし(A と B の T = 0.125)の差は 836 画素(> 8)= 参照は同等とみなせる。T = 0.125 でも B が +0.09 ms 遅い。
- パスごとの GPU 時間(`rendergraph.dump` × 10 の中央値、A, B, B, A の平均): ShadowCascade2 +0.030、ShadowCascade3 +0.024、ShadowCascade1 +0.020、VisBufferRaster +0.010、
  VisBufferResolveBinCount +0.006、VisBufferResolve +0.005、MeshletShadowBinClassify +0.005、ShadowCascade0 +0.005。カリング(HierarchyLevelMulti −0.005、CullMulti −0.003)は少し下がる。
- 描く量は減るのに、ラスタと影が伸びる。最初は「分類をまたぐ多材質クラスタの二重起動」と推定したが、数えると違った(下の表)。
- `stats.Meshlet` に多材質の欄を足して数えた(`[MeshletStatsMulti]`。B、既定の T):

  | ビュー | 多材質クラスタ / 可視 | 範囲数の平均 | 分類(Masked / 両面)をまたぐもの |
  |---|---|---|---|
  | 主ビュー | 1,255 / 34,757(3.6%) | 2.06 | 16 |
  | cascade1 | 946 / 23,549(4.0%) | 2.04 | 4 |
  | cascade2 | 3,449 / 45,307(7.6%) | 2.06 | 22 |
  | cascade3 | 5,288 / 40,929(12.9%) | 2.12 | 19 |

  二重起動はほぼ無い(0.05% 未満)。Masked クラスタ数の +1% は DAG の切り口の違い(Masked だけのクラスタが増えた)。多材質の割合は遠いカスケードほど高く、伸びもそこに出る。
- 原因 = 不透明の MS が、全範囲を採るとき(多材質クラスタのほぼ全部)もスレッドごとに範囲表を引いて三角形番号へ写していた(`MeshletSelectedTriangle` のループ)。
  **直した(2026-10-31)**: `MeshletSelectedTriangleIndex`(`MeshletGpuScene.slang`)= 採った三角形数がクラスタの三角形数と同じなら三角形番号 = スレッド番号で表を引かない
  (`keptTriangles` はグループ内で一様 = 分岐は割れない)。不透明の主ビュー MS と影 MS が使う。Masked の MS は範囲の slot を使うので従来どおり。
  ABBA をやり直した結果(`mm_ab2`): A 11.788(11.724..11.819)/ B 11.820(11.788..11.849)= **+0.032 ms(+0.27%)**(前は +0.131)。run ごとの中央値は A 11.74〜11.81、
  B 11.80〜11.84 で、まだ B が上。残りの差と画質の差は簡約の側(重みの掃引へ)。
- **材質の罰金の重みの掃引**(変種の印 `M<w>` を足した。`MM_M1` / `MM_M0` = MM_B を供給元にメッシュだけ cook し直し。多材質のメッシュ 261 個だけ変わる)。
  参照(A の T = 0.125)から外れた画素 > 8:

  | | 最終色 | 法線ビュー | 主ビューの三角形 |
  |---|---|---|---|
  | A(サブメッシュごと) | 24,987 | 33,692 | 3,365,963 |
  | B(重み 0.5) | 26,925 | 34,247 | 3,347,106 |
  | M1(重み 1.0) | 26,608 | 33,893 | 3,348,848 |
  | **M0(重み 0)** | **26,063** | **33,566** | 3,346,817 |

  重みを下げるほど良い。M0 は法線ビューで A より参照に近く、最終色の A との差は +7.8% → +4.3%。c01 では材質の境界を守るより形を守るほうが効く。
  GPU(ABBA `mm_ab3`、A 対 M0): 遅い状態の run どうしで A 11.72〜11.84 / M0 11.76〜11.86 = +0.03 ms 前後(B と同じ)。
  **既定を `materialAttributeWeight = 0` に変えた**(器の中の改善 = B → M0 で画質が上がり時間は同じ)。0 では `BuildMaterialSimplifyAttributes` は空を返す(罰金なし・
  簡約後の三角形の材質は角の多数決だけ)。
- **run ごとの二つの状態(別件・未解決)**: 同じ cook・同じ条件でも、run 全体が 1.2 ms 速い状態に入ることがある(B / M0 で約 30 run 中 3 回、A は約 40 run で 0 回)。
  速い run は影の 4 カスケードが 20〜28%・VisBufferRaster が 4% 速く、他のパスと描く量は同じ = ラスタの処理効率が run ごとに違う(深度ターゲットの配置など起動時に決まる
  状態を疑う。未確認)。A/B は遅い状態の run どうしで比べた。原因が分かれば 1 ms 規模の改善の余地。
- **3b を opt-in で入れた(2026-10-31)**: `MeshletBuildOptions::lod0WholeMesh`(既定 false、変種の印 `W`)= LOD0 も全サブメッシュの三角形を 1 回の `BuildAndEmit` に渡し、
  材質をまたぐ LOD0 クラスタは範囲表を持つ。テスト `MeshletCookTest.Lod0WholeMeshKeepsTrianglesAndSlots`(LOD0 の (三角形, slot) の多重集合が元と一致・LOD0 に多材質あり・水密)。
  **c01 の結果 = 不採用(opt-in のまま)**: `MM_W`(W、重み 0)対 `MM_M0`。参照から外れた画素 > 8 は最終色 26,064 → 27,722・法線 33,566 → 34,103(悪化)、
  主ビューの三角形 +0.5%、多材質クラスタ 1,210 → 2,438・分類をまたぐもの 15 → 154、予約 capacity 5,335,757 → 5,327,450(−0.16%)。
  ABBA(`mm_ab4`): M0 11.349 / W 11.445 = **+0.096 ms**、run ごとの中央値は M0 11.30〜11.36・W 11.40〜11.45 で重ならない。
- 材質の重み 0 で 2 本のテストの前提がぎりぎりで崩れた(`WeightedGroupingReleasesMoreBorderVerticesThroughBuildMeshlets` = 割合 82.5% 対 82.8% で逆転、
  `AttributeResolveKeepsDagWatertightAndLockedVertices` = 「1 点標本」の 1 頂点の接線が 54°。後者は作業前の基準でも同じ型で落ちていた)。どちらも材質の罰金を見るテストでは
  ないので、テストの中で検証済みの重み 0.5 を明示した(上限・比較は変えていない。既定 0 の経路はこの 2 本では見ない)。
- GPU 時間の絶対値は時間帯で動く(同じ A が 11.8 → 11.35)。比べるのは同じ ABBA の中だけ。
- **頂点カラーの重みの掃引**(2026-10-31、ユーザーの指摘「色の重みが大きすぎでは」。変種の印 `C<w>` を足した)。`colorAttributeWeight` の既定 0.5 は法線と同じ値で
  RGBA の 4 成分に掛かり、段の誤差(簡約の誤差を辺の長さで頭打ち)にもそのまま入る。c01 で頂点カラーを持つメッシュは 25 個(重みで product が変わった数)。
  同じビルドの既定 `MM_D`(= MM_M0 とビット一致)に対して、参照から外れた画素 > 8(同じ実行の中で比べた):

  | 色の重み | 最終色 | 法線ビュー | 主ビューの三角形 |
  |---|---|---|---|
  | 0.5(既定) | 26,194 | 33,737 | 3,346,817 |
  | 0.1 | 26,093 | 33,544 | 3,346,911 |
  | 0 | 25,725(−1.8%) | 33,462(−0.8%) | 3,346,141 |

  ABBA(`mm_ab5`、0.5 対 0): 11.354 / 11.357 = +0.003 ms(同じ)。
  **0〜0.2 の細かい掃引**(`mm_color2`。参照 T = 0.125 を同じ時間帯に撮り直し。影響域 = どれかの重みで画が変わった画素、最終色 17,496 / 法線 8,043):

  | 色の重み | 最終色 > 8 | 法線 > 8 | 影響域の平均誤差(最終色 / 法線) |
  |---|---|---|---|
  | 0.5(既定) | 25,622 | 33,544 | 2.64 / 2.42 |
  | 0 | 25,285 | 33,448 | 1.87 / 1.81 |
  | 0.05 | 25,710 | 33,544 | 2.73 / 2.72 |
  | 0.1 | 25,646 | 33,515 | 2.51 / 2.36 |
  | 0.15 | 25,627 | 33,495 | 2.50 / 2.26 |
  | 0.2 | 25,646 | 33,488 | 2.53 / 2.38 |

  良くなるのは 0 だけで、0.05〜0.2 は 0.5 と同じ水準(重みの大きさではなく「色を見るか見ないか」のスイッチとして効いている)。推定: c01 の頂点カラーは
  塗り分け(三角形内で一定)で、色の飛びをまたぐ縮約の費用 = 重み × 色の差が 0.05 でも位置の誤差より大きく、どの重みでも同じ縮約を避ける(未確認)。
  **既定は 0.5 のまま(2026-11-01 ユーザー判断)**: 0 にすると `MeshVertexAttributes.SimplificationKeepsColorFeatures`(既定の重みに頼る。`VertexColorUv1.md` §2.5「簡約は色を見る」の見張り)が落ちる = 縞の頂点が色を見ない簡約と同じ 81 個になり、頂点カラーの模様が粗い段で消える。c01 の得(25 メッシュで参照からの差 −1.8%)より約束を優先した。
- **法線 × 色の重みの組み合わせ**(2026-10-31、ユーザー指示。変種の印 `N<w>` を足した。法線 {0, 0.1, 0.25, 0.5, 0.75, 1} × 色 {0, 0.5} の 12 通り)。
  法線の重みは同じ T で三角形数を大きく動かす(主ビュー 0.1 で −36%・1.0 で +29%)= LOD のしきい値と同じ「どこまで粗くするか」のつまみなので、同じ T では比べられない。
  組み合わせごとに主ビュー T = 0.8k・影 T = 1.0k の k を振って画質とコストの曲線を作り(`mm_tsweep`、`t_sweep.py` / `t_table.py`)、既定(法線 0.5・色 0・k = 1)と
  同じ画質での三角形数を補間した(log 線形)。色は全部の法線の重みで 0 が同等以上だったので色 0 で曲線を作った。

  | 法線の重み | 最終色の平均誤差 1.35 での主ビュー / 影の三角形 | 法線ビューの平均誤差 1.639 での主ビュー / 影の三角形 |
  |---|---|---|
  | 0 | 7.05M / 26.0M | 6.36M / 23.1M |
  | 0.1 | 3.93M / 13.6M | 3.82M / 13.3M |
  | 0.25 | 3.53M / 12.2M | 3.42M / 11.8M |
  | **0.5(既定)** | **3.33M / 11.3M** | **3.35M / 11.3M** |
  | 0.75 | 3.60M / 12.3M | 3.51M / 12.1M |
  | 1.0 | 3.80M / 13.1M | 3.56M / 12.4M |

  **法線の重みは既定 0.5 が最良**(どちらの画質の基準でも、同じ画質で三角形が最も少ない。両隣の 0.25 / 0.75 より 2〜8% 少ない)。0 は形だけを見るので同じ画質に
  約 2 倍の三角形が要る。= 法線の重みは大きすぎない。**ベスト = 法線 0.5・色 0**(色 0 は同じ三角形数・同じ GPU 時間で画質だけ良い。`mm_ab5`)。
- 計測の罠: Git Bash から python に `label=/e/Temp/...:0.1,0.2` のように `:` を含む引数を渡すと MSYS がパスを Windows 形式に直さず、Zen-Entry に `/e/Temp/...` が
  渡ってレベルを読めない(「product の decode に失敗」)。パスは `E:/Temp/...` で渡す。`t_sweep.py` は統計が空の run を結果にせず止める。
- 判定: **同じ T で画質がわずかに悪く、GPU も遅い = 採否の条件(同等画質で悪化しない)を満たさない。** §5 の順では次は 3b・`materialAttributeWeight` の掃引・
  `kOptimizeClusters`。
- **ユーザー決定(2026-10-31): 「器を先に、簡約器はその中」。** 器 = 1 メッシュ 1 DAG と多材質クラスタの形式を先に確定し、既定 `wholeMeshDag = true` を残す。
  簡約器(と cook の切り方)の改善はこの器の中で行う。上の +1.1% / 画質差は器を戻す理由にせず、器の中で詰める課題として扱う(§5 の採否の条件は、
  器そのものではなく器の中の各改善に掛ける)。従来経路(`SD`)は A/B の基準として残す。
- 計測スクリプト(以前の `c01_ab.py` / `zen_perf.py` は消えていたので作り直した。リポジトリには取り込んでいない): `E:/Temp/tb/c01/mm_scripts/` の `c01_ab.py`(ABBA)、
  `c01_detail.py`(パスごとの時間・`stats.Meshlet`・撮影)、`cook_mm.sh`(c01 の 2 変種)、`cook_rc.sh`(RenderCheck の 27 レベル)。生データは `E:/Temp/tb/c01/mm_ab1`・`mm_detail`・`mm_ref`。

**未実施**: 階層カリング 0 での A/B、生成 DXIL の確認(§5 の 3)、重み 0.25、`kOptimizeClusters`、run ごとの二つの状態の原因。
