# メッシュの頂点の圧縮(cook 後の製品の大きさ)

作成: 2026-11-12。状態: **段 A = 実装済(2026-11-12)/ 段 B・段 C = 設計(実装前・ユーザー判断待ち)**。
関連: `MeshStreaming.md`(ページ化・ページは既に 16 B の頂点)/ `VertexColorUv1.md`(追加の頂点属性)/ `MeshletCookQuality.md` §118(UE との大きさの実測)/
`MeshVertexPack.h`(GPU の頂点の形 = 真実はコード)。

## 0. 発端と現状(実測・Venice の StaticMesh 584 個・LOD0 469 万三角形)

| | 合計 | LOD0 の三角形あたり | 内訳 |
|---|---|---|---|
| UE 5.8 の cook 済み(圧縮前・440 パッケージ・423 万三角形) | 264.9 MB | 62.6 B | `MeshletCookQuality.md` §118.1 |
| Zen 段 A の前 | 324.1 MB | 69.1 B | 頂点 fp32 48 B × 321 万 = 154 MB・追加属性 12 B = 38 MB・LOD0 の index 56 MB・クラスタの頂点参照 29 MB・三角形 37 MB・他 8 MB |
| **Zen 段 A の後**(`a119_SNKP`) | **208.5 MB(−36%)** | **44.5 B(UE の 0.71 倍)** | 頂点 16 B = 51 MB・追加属性 8 B = 26 MB・他は同じ |

分かったこと(調査):
- GPU 上の頂点は元から 16 B(位置 = 世界共有格子の snorm16 × 3・接線の角度 16 bit・法線 = 八面体 snorm16 × 2・UV0 = half × 2)+ 追加属性 8 B(色 RGBA8 + UV1 half × 2)。
  ページ化メッシュ(`MeshStreaming.md` §4.2)は cook 時にこの形へ詰めてページに入れている。
- **fp32 の 48 B がディスクに残っていたのは非ページ化メッシュだけ**だが、Venice では追加の頂点属性(UV1 / 頂点色)を持つメッシュがページ化の対象外
  (`BuildMeshStreamingLayout` の条件)なので、584 個のほぼ全部が非ページ化 = fp32 のままだった。実行時はロードのたびに fp32 から 16 B へ詰め直していた。
- 実行時に fp32 の頂点を CPU で読む消費者は無い(GPU 化の入口 `StaticMeshRenderResource::Create`・統計の頂点数・「頂点が空なら破損」の検査の 3 か所だけ。物理は別の bulk)。

## 1. 段 A: 非ページ化メッシュの頂点を GPU に置く形で書く(実装済)

- 製品の旗 `kMeshProductFlagPackedVertexStream`(`productFlags` bit2)。立っていれば:
  - 頂点の bulk(`mesh_bulk::kVertices`)= **GPU に置くバイト列そのまま**: `[頂点ヘッダ 32 B][16 B × 頂点][植生 8 B × 頂点(集合体だけ)][追加属性 8 B × 頂点(あれば)]`。
  - `MeshProduct::vertexStride` = 16(`kPackedMeshVertexStride`)。植生・追加属性の bulk は空(数 `foliageVertexCount` / `vertexAttributeCount` と `vertexAttributeFlags` は残す)。
  - ページ化(`kMeshProductFlagPaged`)・描画データ無し(`kMeshProductFlagNoRenderData`)とは両立しない(読み手が拒否)。
- **同じ関数で詰める**: `BuildPackedMeshVertexStream`(`MeshVertexPack.h`)を cook(`WriteMeshAssetFile` の `MeshWriteOptions::packVertexStream`)と実行時(fp32 の view の GPU 化)が共有する
  = 同じ入力から同じバイト列。量子化の定数は bounds から決まる(`ComputeMeshVertexQuantization`)。**GPU の形・シェーダ・RT の BLAS は変えていない**。
- 書き手: `MeshCookHost`(`ZenCookStaticMesh`)が `packVertexStream = true` を立てる。`MeshWriteOptions` の既定は false(テスト・プレビューの書き出しは fp32 のまま)。
- 読み手(`OpenMeshPayload`): bulk の大きさが `32 + 16 × 頂点 + 8 × 植生の数 + 8 × 追加属性の数` と一致しなければ失敗(fail-loud)。`RenderMeshView::packedVertexStream` /
  `packedVertexCount` に載せ、`vertices` / `foliage` / `vertexAttributes` は空。退避(`EvictRenderBulk`)・再取得(`AdoptRenderBulkFrom`)は他の描画 bulk と同じ。
- 実行時: `StaticMeshRenderResource::Create` は `packedVertexStream` があればそのまま GPU へ置く(詰め直さない)。`ResStaticMesh` の「頂点が空 = 破損」の検査と頂点数の統計、
  `RenderMeshSystem::Resolve` の未解決の判定は詰めた頂点を「頂点あり」と数える。
- fp32 が要る道具・テスト: `ReadMeshAssetFile(path, RenderMeshData&)` が `DecodePackedMeshVertexStream` で復号する(量子化済みの値。位置は刻みの内・法線 0.1° 以内・UV は half)。
- **製品の版(`ProductTraits<MeshProduct>::kVersion`)は変えていない**: 欄は足しておらず、旗と stride で読み分ける。古い fp32 の製品はそのまま読める。古い実行時は新しい製品を
  stride の不一致で拒否する(黙って誤読しない)。cook ツールの版が変わるので、次の cook でメッシュは焼き直される。
- 検証:
  - `MeshVertexAttributes.PackedVertexStreamProductMatchesRuntimePackingAndDecodes`: cook が詰めたバイト列 = 実行時が fp32 から詰めるバイト列(memcmp)・fp32 の製品より小さい・
    退避 / 再取得で span が戻る・復号の精度。関連 36 件 PASS(Debug)。
  - 場面(`a116_SNK` 対 `a119_SNKP`・c01〜c03・T 1.0): 三角形数・diff8 / diff32 / bc8 / bc32 が完全に同じ、法線とベースカラーの画は c02 / c03 で差 0 画素(c01 は水面の 244 画素)。
  - RenderChecks: (結果は §4)
- 効果: 製品 324.1 → 208.5 MB(−36%)。ロード時の詰め直し(頂点あたり八面体・接線の角度の計算)が無くなる(時間は未計測)。Hoppe 候補は 417 → 約 270 MB の見込み(未計測。頂点 +48% が 16 B で効く)。

## 2. 段 B(設計・未実装): LOD0 の index を小さくする / 追加属性つきメッシュもページ化する

残りの大きい列は LOD0 の index 56 MB(u32)・クラスタの頂点参照 29 MB(u32)・三角形 37 MB(u32 = 8 bit × 3 + 予備)。
- B1: LOD0 の index を u16 にする(頂点 ≤ 65,535 のメッシュ)。−28 MB 前後。消費者 = レガシー描画・RT の BLAS・代用形状(index の形式を増やす)。
- B2: 追加属性(8 B)をページの頂点にも持たせて、UV1 / 頂点色つきのメッシュをページ化の対象にする(`VertexColorUv1.md` §4 の制限を外す)。ページ化メッシュは LOD0 の頂点・index を
  持たないので、大きいメッシュでは LOD0 の index 列が丸ごと消える。ストリーミングも効くようになる(今は Venice の大半が常駐)。ページの形式が変わる(ストリーマ・カリング・リゾルブの offset)。
- B3: クラスタの頂点参照を u16(ページ内 / メッシュ内の頂点 ≤ 65,535)に、三角形を 3 B に。

## 3. 段 C(設計・未実装): クラスタごとの可変ビットの量子化(公開されている Nanite の講演の形)

`MeshletCookQuality.md` §118.3 の試算(街灯 4,465 → 930 KB・場面 75〜110 MB)。頂点をクラスタごとに持ち、位置をクラスタの箱からの相対で必要なビット数だけ、法線 18 bit、UV をクラスタの範囲で量子化、
接線は導出、index は 6〜10 bit。**GPU の形が変わる**ので段 A / B とは重さが違う:
- 全部の vertex-pull シェーダ(`ZnShaders.Scene.MeshVertex` の復号・VisBuffer のリゾルブ・MS / SW ラスタ・影・Masked)がビット列の復号になる。GPU 時間の評価が要る。
- RT の BLAS は今の頂点バッファを `R16G16B16A16_SNORM` で直読みしている。ビット詰めの頂点は読めないので、BLAS 用の位置を別に持つ(代用形状など)。
- グループの縁の頂点が隣のクラスタと 1 bit でもずれるとひびになる。今は世界共有格子で構造的に防いでいる。クラスタごとの刻みにするなら縁の頂点を同じ格子に乗せる規則が要る。
- Hoppe の「頂点 +48%」はこの形式ではほぼ消える(クラスタの頂点参照は +0.6〜5%)。段 A では 16 B × 増えた頂点ぶんが残る。

## 4. 検証の記録(段 A・2026-11-12)

- 単体: `MeshVertexAttributes.*`・`MeshStreaming*`・材質・印のテスト 36 件 PASS(Debug)。`MeshVertex*` / `StaticMeshRenderResource*` / `MeshStreamerGpuTest.*` など 32 件 PASS。
- 場面: `a116_SNK`(fp32)対 `a119_SNKP`(詰めた頂点)= 製品 324.1 → 208.5 MB、c01〜c03 の三角形数と diff8 / diff32 / bc8 / bc32 が同一、法線とベースカラーの画は c02 / c03 で差 0 画素。
- RenderChecks(`.\Verify.ps1 -SkipRegen -SkipBuild -SkipTests -SkipPresubmit -RenderChecks`・Debug・28.3 分): **9 シナリオとも PASS**(distant-shadows / gltf-feature-tests /
  gpu-validation / mesh-streaming / output-dither / shadow-cache-equivalence / shadow-occlusion-equivalence / sw-raster-tiles / texture-streaming)。
  未確認: RenderCheck のシナリオのレベルが新しい cook ツールで詰めた頂点に焼き直されたか(古い fp32 の製品も読めるので、どちらでも通る)。
- `Zen-RenderIntegrationTests`: `GroomBinding.ProceduralHairBallAppearsInTheRenderedFrame` と `SubsurfaceProfileBinding.*` 2 件は**以前からの失敗**(2026-11-09 の Verify のログに同じ 3 件)。
  `ComponentRenderBinderRegistry.EngineRegistrationCoversAllRenderableComponentTypes` は SkyLight の結線(`SkyLight.md`)で登録数が 21 → 22 になった分の期待値を直した(頂点とは無関係)。
- 未実施: Verify 全体(全テスト)・Profile の RenderChecks・ロード時間の計測・Hoppe 候補の構成での大きさの実測。
