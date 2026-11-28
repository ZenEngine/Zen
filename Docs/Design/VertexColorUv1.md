# 頂点カラー(COLOR_0)と第 2 UV(TEXCOORD_1)

状態: 実装済み(2026-10-02。§7)。設計は Codex の設計レビュー 2 巡(`Saved/CodexReview/vertex-color-uv1-design/`)。glTF Feature Tests 段 3 の最後(`GltfFeatureTests.md` §3。VertexColorTest / MultiUVTest)。
関連: `Foliage.md` M1(頂点属性ノード・追加ストリームの計画)/ M3(植生ストリーム = 本書の前例)、`MeshStreaming.md` §1(ページ化の対象外)、
`LitTranslucency.md`(SurfaceContext を組み立てる共有関数 `MeshSurfaceContext`)。

## 1. 目的と範囲

- マテリアルが**頂点カラー**(RGBA)と**第 2 UV** を読めるようにする。グラフのノード = `Vertex Color` / `Texture Coordinate`(Index 0/1)。
- glTF: `COLOR_0` を持つプリミティブは仕様どおり baseColor(rgb と a)に掛ける。`texCoord: 1` のテクスチャは UV1 で読む
  (今の「UV0 で代用」の既知の差を外す)。
- 既存アセットの見た目・性能・メモリは変えない(追加の属性を持たないメッシュは今と同じバイト列・同じ経路)。

**対象外(v1)**:

| もの | 扱い |
|---|---|
| FBX の頂点カラー / UV1 | インポータは読めている(`FbxImport.cpp`)が、cook へは運ばない(今どおり)。運ぶとページ化から外れる(§4)ので、FBX は「マテリアルが使う」と分かる手段(取り込み設定)を足すときに別途 |
| スキンメッシュ | スキニング出力は 16B パックだけ。追加ストリームを持たない(既定値で描く) |
| 頂点段(`VertexContext`)での参照 | WPO から頂点カラーを読むのは植生の計画(`Foliage.md` M1)。位置だけを読む経路(影・ラスタ・velocity)全部に取得を足すことになるので別段 |
| COLOR_1 以降・TEXCOORD_2 以降 | 使うサンプルが無い |
| ページ化メッシュの追加ストリーム | §4。追加ストリームを持つメッシュはページ化しない(植生ストリームと同じ) |
| パストレーサ・プローブ焼き・デバッグ表示のヒット | 既定マテリアルの近似で読むだけ(頂点カラー = 白、UV1 = UV0)。今の UV0 の扱いと同じ粒度 |
| UV1 で読む法線マップの接空間 | 接線は UV0 から作る(MikkTSpace・cotangent frame とも)。glTF の `normalTexture.texCoord = 1` は UV1 で読むが、向きは UV0 基準のまま = **既知の差として報告**する(§3.4) |
| 集合体 cook(`aggregateGeometry`)の追加属性 | 集合体は新しい頂点(統合四角形)を足す。v1 は追加属性を**捨てて cook の診断に警告**を出す(植生は頂点カラーを使っていない) |

## 2. データの流れ

```
glTF COLOR_0 / TEXCOORD_1
  → Gltf2Asset: MeshDescriptor の color ch0 / texCoord ch1(角ごと)        … 既存の器(kMaxMeshColorChannels=4 / UV 8)
  → BuildRenderMesh(options.vertexAttributes = 何を運ぶか)
      → RenderMeshData.vertexAttributes(vertices と同じ index・8B)+ vertexAttributeFlags
      → 溶接キー = StaticMeshVertex 48B + 追加属性 8B(色や UV1 が違う角は別頂点のまま)
  → ZMGI v3(末尾に任意ブロック。v2 も読める = 再 import 不要)
  → MeshProduct Field 54〜56(数・チャンク・フラグ)+ bulk 行 13(kVertexAttributes)
  → StaticMeshRenderResource: パック頂点(+植生)の後ろへ追記、頂点ヘッダ +20 = offset、+24 = フラグ
  → シェーダ: LoadMeshVertexAttributes(頂点バッファ, 頂点 index, uv0)→ color0 / uv1
  → SurfaceContext.color0 / uv1 / uv1Ddx / uv1Ddy
```

### 2.1 追加ストリームの形

CPU・製品(`StaticMeshVertexAttributes` 12B)と GPU(8B)で形が違う。UV0 と同じ考え方(CPU は float、GPU へ上げるときに half へ詰める)。

| 置き場所 | 中身 |
|---|---|
| CPU / 製品 12B | `float uv1[2]` + `uint8_t color0[4]`(RGBA8 UNORM。BuildRenderMesh で量子化 = 溶接は量子化後の値で比べる) |
| GPU 8B | 下表 |

| byte | 中身 |
|---|---|
| 0..3 | color0 = RGBA8 UNORM(**リニア**。glTF の COLOR_0 はリニア。float は [0,1] にクランプして量子化) |
| 4..7 | uv1 = half2(UV0 と同じ精度・同じ規約 = V フリップなし) |

- フラグ(`kVertexAttributeColor0 = 1` / `kVertexAttributeUv1 = 2`)が「その属性を持つか」を表す。持たない属性の欄は
  既定値で埋める(色 = 白 / UV1 = 0)。シェーダは**フラグを見て**既定値に差し替える(UV1 を持たないメッシュの UV1 = UV0)。
- 1 本のストリームに両方を置く理由: 取得は 1 回の `Load2`。別々にすると index の計算と分岐が 2 倍になる。片方だけでも 8B
  (頂点 16B に対して +50%)だが、追加属性を持つメッシュは少数(glTF で COLOR_0 / TEXCOORD_1 を持つものだけ)。
- **すべての角が白(1,1,1,1)の COLOR_0 は持たない扱い**(フラグを立てない)。両方とも無ければストリーム自体を作らない
  (= 今のメッシュとバイト単位で同じ)。

### 2.2 頂点バッファのヘッダ

今の 32B ヘッダ: `float3 bias / float step / +16 植生 offset / +20..31 予約`。

- **+20 = 追加属性ストリームの byte offset**(頂点バッファ先頭から。0 = 無し)。**+24 = フラグ**。+28 は予約のまま。
- 並び: `[ヘッダ 32B][パック頂点 16B × N][植生 8B × N(あれば)][追加属性 8B × N(あれば)]`。
- ヘッダを書く場所は `StaticMeshRenderResource::Create` と C++ の `WriteMeshVertexHeader` の 1 か所。ほかのパック頂点の作り手
  (地形・海・スキニング出力・スプライン・川・エディタのプレビュー)は +20 を 0 のまま = 既定値で描く(今と同じ見た目)。
  ゼロ初期化されていることを確かめる(§6 の監査項目)。

### 2.3 製品(MeshProduct)

- Field 54 `vertexAttributeCount`、55 `vertexAttributeChunk`(bulk 行 13)、56 `vertexAttributeFlags`(Field 40〜53 はページ化が使用済み)。
  `mesh_bulk::kVertexAttributes = 13`(`kCount = 14`)、`IsRenderChunk` に含める(GPU 化後に evict できる)。
- **CPU bulk の寿命**: `RenderMeshView` に `vertexAttributes` の span を足し、`EvictRenderBulk`(span を空にしてから解放)と
  `AdoptRenderBulkFrom`(span の引き継ぎ)の両方で扱う。テストは「ロード → 退避 → 再取得 → 属性値の照合」(製品の往復だけでは
  退避後の宙ぶらりんの span を検出できない)。
- ZPRB は Field の追加で `ProductTraits<MeshProduct>::kVersion`(生成ハッシュ)が変わる → **既存の cooked メッシュは読み込みで
  弾かれて再 cook**(派生キャッシュの通常の流れ。`GltfFeatureTests.md` の「全再 cook」はこれ)。
  手順: cook が通ることをエディタ・CLI の両方で確かめ、Sandbox の cooked を作り直す。
- `RenderMeshView` / `OpenMeshPayload` が新しい bulk を読む。数が `vertexCount` と合わなければ失敗(黙って捨てない)。

### 2.4 ZMGI(取り込み中間)

- v3: v2 のレイアウトの**末尾**(skinned ブロックの後)に `[attributeFlags u32][attributeStride u32 = 12][attributes × vertexCount]`
  (CPU の `StaticMeshVertexAttributes`)。flags = 0 ならブロックは `[0][12]` の 8B だけ。
- 読み手は v2(ブロック無し = 追加属性なし)と v3 を受ける。C# のミラー(`ImportedMeshGeometry.cs`・`FbxSceneManifest.cs` の
  magic/version)も同じ規則。v1 は今どおり弾く。不正な flags(未知のビット)・stride ≠ 12・サイズ不足は失敗。
- **移行**: v2 を読めるのは「既存アセットを今の見た目のまま再 cook できる」ため。v2 には色も UV1 も入っていないので、
  **COLOR_0 / TEXCOORD_1 を持つ glTF を新しい見た目にするには再 import が要る**(ジオメトリ = ZMGI とマテリアルの結線の両方が
  取り込み側の生成物)。glTF Feature Tests のステージは取り込みスクリプトで作り直す(`Import-GltfFeatureTests.ps1`)。

### 2.5 LOD(メッシュレットの簡約)とテクスチャストリーミング

- **簡約**: `BuildMeshlets` の `meshopt_simplifyWithAttributes` は今、法線 3 + UV0 2 の 5 成分を見る(`StaticMeshVertex` から
  直接)。追加属性を持つメッシュでは、属性の配列を別に作って **color0 4 成分 + uv1 2 成分**を足す(重みは UV0 と同じ考え方:
  色は 0..1 の差がそのまま見た目の差、UV1 は UV0 と同じ重み)。持たないメッシュは今と同じ 5 成分のまま(結果のバイト列が
  変わらない)。
- **色の境界・UV1 の継ぎ目は固定しない**(2026-10-12 変更。`MeshletBoundaryPricing.md` 段階 1 D1 / D2 / D2'。それまでは同じ位置の複製で
  色 / UV1 が違う位置を `meshopt_SimplifyVertex_Protect` で全段固定していた): 継ぎ目は `meshopt_SimplifyPermissive` でまたいで潰せる。
  またいで潰すときは、またいだ分の色 / UV1 の飛び(重み付き)が縮約の費用と段の誤差に入る(meshoptimizer の返り値。辺の長さで頭打ち)。
  **境界線のずれを段の誤差の下限に入れる経路(D2')は opt-in の実験経路(既定 Off)**(2026-10-13 に cook の既定から外した。
  `MeshletBoundaryPricing.md` §9.7): `MeshletBuildOptions::discontinuityBound`。cook の既定(`MeshletBuildOptions` の構造体の既定 =
  `MeshCookHostApi.cpp` の `kCookMeshletOptions`)は `Off`(cook ホストを通らない生成 = テスト・エディタのプレビュー・植生のランタイム生成も同じ。2026-10-13 に揃えた)。外した理由: Venice c01 で
  参照(LOD0)との差分画素を揃えて比べると、D2' を入れた cook は同じ画質に要る三角形(主ビュー・影)と GPU 時間が多かった(同 §9.6 / §9.7)。
  したがって cook の既定では、境界線の**形**のずれ(三角形の中で色 / UV1 が一定の塗り分けの線が動く・消える)は段の誤差に入らない
  (属性二次形式は同じ値の wedge への移動を 0 と数える = `MeshletBoundaryPricing.md` D2)。保証は幾何の誤差と属性の飛びの分だけで、
  「境界線のずれが見えない距離まで粗い段を選ばない」保証は D2' を有効にしたとき(`Full`)だけ。
  D2' を有効にしたときの形: **境界線のずれ**(入力と出力の不連続線を種類ごと・端点を共有する連結成分ごとに対応させた二方向の標本距離
  `DiscontinuityDeviation`)が段の誤差の**下限**に入る(辺の長さで頭打ちにしない。`EdgeCapped` は辺の上限で頭打ち)。動いた境界線
  (入力と出力で端点を共有する成分)のずれの投影がしきい値(`r.VisBuffer.LodPixelError`、既定 1.0 px。2026-11-04 までは 0.8)を超える距離ではその段を選ばない。
  消えた境界線はその成分の半径(消えた領域の大きさの代用)、端点を共有しない「跳び」は新しい線から元の線までの距離で受ける(いずれも標本上の
  最大距離で上界ではない)。
  追加属性を持つメッシュはページ化しない(§4)ので常に常駐。UV0 の継ぎ目も同じ契約で、ページ化メッシュでは必要なページが常駐しているとき
  (非常駐なら常駐している粗いクラスタで代用する `MeshletCullMath.slang` の `selfOk || !childResident`。`MeshStreaming.md` §5.4)。
  「境界が残る」保証ではない(`MeshletCookQuality.md` §1 の辺の上限は上限であって下限ではない)。色 / UV1 を継ぎ目として比べるのは
  `vertexAttributeFlags` が立っているときだけ(簡約が見る属性と同じ)。
  テスト: (a) 色を見る簡約が粗い段でも縞を 2 倍超残す(`MeshVertexAttributes.SimplificationKeepsColorFeatures`。色を見ない簡約との相対比較)、
  (b) D2' を有効にした(`Full`)とき、色の境界線が動いた / 消えたグループの段の誤差 ≥ テストが独立に測った境界線のずれ × 0.9
  (`MeshletCookTest.DiscontinuityDeviationEntersStepError`)と、`Off` / `EdgeCapped` が段の誤差だけを変えて簡約の結果を変えない
  (`MeshletCookTest.DiscontinuityBoundOptionsChangeOnlyStepError`)、(c) 属性の飛びが meshoptimizer の返り値に入る
  (`MeshletCookTest.MeshoptAttributeErrorEntersResultError`)。
- **集合体 cook**: §1 の対象外(追加属性を捨てて警告)。頂点数が追加ストリームと合わない製品を作らない。
- **テクスチャストリーミングの密度**(2026-11-28 変更): UV0 と UV1 の密度は**別々に** cooked へ持つ(`subMeshUvDensity` = UV0、
  `subMeshUv1Density` = UV1)。どちらを使うかはマテリアルがテクスチャごとに知っている(`MaterialProductTexture::uvSetMask`。
  コンパイラが UV の式をたどって TexCoord の番号を集める): UV0 だけで読むテクスチャは UV0 の密度、UV1 だけなら UV1 の密度、
  両方・メッシュの UV でない座標・不明なら**低い方**(= 細かい mip を要求する側)。**0 = 不明**(UV が退化して面積を持たない。
  ストリーマは直径の近似へ切り替える)は正の値を上書きしない: 両方が正 → 低い方 / 片方だけ正 → その値 / 両方 0 → 0。
  - それまでは cook が低い方を 1 つだけ持っていた。UV1 がライトマップ用のメッシュ(UE 由来の資産)は UV1 に潰れた面を持つことがあり、
    UV0 で読む色・法線のテクスチャまで最高解像度を要求していた(Venice の噴水: UV0 の密度 0.163 に対し UV1 は 0.00005 = 42 m 先・
    視錐台の外でも mip 0。街灯は 0.516 に対し 0.049 = 約 3.4 段の過剰)。
  どのテクスチャがどちらの UV で読まれるかはメッシュ側では分からないので、保守的に両方を満たす。

## 3. シェーダ

### 3.1 取得(`ZnShaders.Scene.MeshVertex`)

```slang
public struct MeshVertexAttributes { public float4 color0; public float2 uv1; };
// uv0 = その頂点の UV0(UV1 を持たないメッシュの UV1 の代わり)。
public MeshVertexAttributes LoadMeshVertexAttributes(ByteAddressBuffer vertices, uint vertexIndex, float2 uv0);
```

- ヘッダの +20 / +24 を読み、offset == 0 なら既定値(白・uv0)。フラグごとに既定値へ差し替える。
- 位置だけの経路(影・ラスタの位置・velocity・picking・選択)は**触らない**。

### 3.2 SurfaceContext

`ZenMaterial.slang` の `SurfaceContext` に `color0`(float4)/ `uv1` / `uv1Ddx` / `uv1Ddy` を足す。組み立てる場所すべてで埋める:

| 場所 | 埋め方 |
|---|---|
| ラスタ(`Material.slang` VS → `MeshVsOut` → `MeshSurfaceContext`) | VS で `LoadMeshVertexAttributes`、補間子 `color0 : COLOR0` / `uv1 : TEXCOORD3`。微分 = ddx/ddy |
| VisBuffer リゾルブ(`VisBufferResolve.slang`) | 三角形の 3 頂点を取得 → 重心補間。uv1 の微分 = 重心の解析的微分(uv0 と同じ式) |
| メッシュレットのマスク(`VisBufferRaster.slang` MS → `VisBufferRasterMask.slang`) | MS で取得、マスクの補間子に足す(マスクが頂点カラーの α や UV1 のテクスチャを読めるように) |
| (2026-10-09 追記)同上のワールド座標 | MS の `positionWorld` をマスクの補間子 `positionWS` に足す(マスクが World Position ノードを読めるように。視線・法線はマスクで使えない = コンパイルエラー。UeSceneComparison_Findings.md F-020) |
| インポスタのマスク(`ImpostorResolve.slang`) | 既定値(インポスタは焼いた絵) |
| 粒子(`EffectParticleMaterial.slang`)・水(`WaterMaterial.slang`)・地形(`TerrainResolve.slang`) | 既定値(色 = 白・uv1 = uv0・微分 = uv0 の微分) |

既定値を埋める処理は 1 つの関数(`SetDefaultVertexAttributes(inout SurfaceContext)`)にまとめ、各所はそれを呼ぶ(重複させない)。

### 3.3 マテリアルのノード(C#)

- `VertexColorNode`: 出力 RGBA / R / G / B / A → `ctx.color0`。
- `TextureCoordinateNode` に `Index`(0 / 1)。1 は `ctx.uv1`。
- Texture Sample の UV に `Texture Coordinate(Index 1)` が直結のときは、UV0 と同じく**解析的勾配**で読む
  (`sampleBindless2DGrad(index, ctx.uv1, ctx.uv1Ddx, ctx.uv1Ddy)`)。VisBuffer リゾルブで三角形境界のミップが壊れないため。
- 生成コードが SurfaceContext のフィールドを読むので、`ZenMaterial.slang` の変更 = モジュールのハッシュ変更 = 全マテリアルの
  再 cook(自動。`MeshVertex.slang` 冒頭の凍結契約)。

### 3.4 glTF のマテリアル

- Gltf2Asset がマテリアルごとに「そのマテリアルを使うプリミティブのどれかが COLOR_0 を持つ」を manifest に書く
  (`usesVertexColor`)。真なら Base Color と Alpha に `Vertex Color` を掛ける(COLOR_0 を持たないプリミティブは既定値 = 白なので
  同じマテリアルを共有しても正しい)。
- `texCoord: 1` のテクスチャは `Texture Coordinate(Index 1)` を UV に繋ぐ(texture transform があれば UV1 に掛ける)。
  既知の差「TEXCOORD_n は未対応 → UV0 で代用」は 2 以上だけに残す。
- `normalTexture.texCoord = 1` は UV1 で読むが、既知の差「法線マップの接空間は UV0 基準」を報告する(§1)。

## 4. ページ化との関係

追加ストリームを持つメッシュは**ページ化しない**(`BuildMeshStreamingLayout` の「ページ化しない条件」に足す。植生ストリームと同じ)。
ページの頂点は 16B パックだけを持ち、追加ストリームをページへ分ける形はまだ無い。対象は glTF で COLOR_0 / TEXCOORD_1 を持つ
メッシュだけ(FBX は運ばない = §1)なので、Sponza などの既存のページ化メッシュは変わらない(RenderCheck `mesh-streaming` で確かめる)。

## 5. 段取り

1. 器: `RenderMeshData` / `BuildRenderMesh`(溶接キー・MikkTSpace の再溶接)/ ZMGI v3 / MeshProduct / bulk(退避・再取得)/
   ページ化の除外 / 簡約の属性 / 集合体の除外 / UV1 の密度。
   CPU テスト(溶接で色違いの角が分かれる・全白は持たない・ZMGI v2 / v3 の往復と不正入力の拒否・製品の往復・退避 → 再取得・
   粗い LOD の色境界・UV1 の密度 = UV0 だけ退化 / UV1 だけ退化 / 両方退化 / 両方有効)。
2. GPU: 頂点ヘッダ +20/+24・`LoadMeshVertexAttributes`・SurfaceContext の 4 経路。GPU テスト: 頂点カラーと UV1 を持つ板を
   ラスタ / VisBuffer リゾルブ / マスクの 3 経路で描き、同じ色になること(色を外すと落ちること)。
3. マテリアル: ノード・コンパイラ・glTF の結線。C# テスト(生成コード・DXIL まで通る・glTF の COLOR_0 と texCoord 1)。
4. Gltf2Asset の読み取り(COLOR_0 = float / unorm8 / unorm16 × VEC3 / VEC4、TEXCOORD_1 = float / unorm8 / unorm16)。
5. ステージの再生成・RenderCheck・スクショ(`Saved/GltfFeatureTests/05_vertex_color_uv1/`)。

## 6. 監査項目(実装時に確かめる)

- パック頂点の作り手すべてがヘッダ +20..31 をゼロにしているか(地形・海・スキニング・スプライン・川・プレビュー)。
- `kMeshVertexHeaderBytes` 区画の予約を使う箇所が他に無いか(+20..31)。
- マスク付きの影(レガシーのシャドウ段・メッシュレットの影)の経路が SurfaceContext をどこで作るか。

## 7. 実装状況(2026-10-02)

- 器: `StaticMeshVertexAttributes`(12B)/ `RenderMeshBuildOptions::vertexAttributes` / 溶接キー 60B / MeshProduct Field 54〜56・bulk 13 /
  ZMGI v3(v2 読み可)と C# ミラー / ページ化の除外 / 簡約の属性(色 4・UV1 2)/ 集合体 cook は捨てて警告 / UV 密度の合成。
- GPU: 頂点ヘッダ +20 / +24(`AppendPackedMeshVertexAttributes`)・`LoadMeshVertexAttributes`・SurfaceContext の
  `color0 / uv1 / uv1Ddx / uv1Ddy`(ラスタ・VisBuffer リゾルブ・メッシュレットのマスク。粒子・水は `SetDefaultVertexAttributes`)。
- マテリアル: `Vertex Color` ノード・`Texture Coordinate` の `Coordinate Index`(UV1 直結は解析的勾配)・頂点段ではエラー。
- glTF: Gltf2Asset が COLOR_0(float / unorm8 / unorm16 × VEC3 / VEC4)と TEXCOORD_1 を読み、マテリアルに `usesVertexColor`。
  グラフは Base Color / Alpha × Vertex Color、`texCoord: 1` は UV1。頂点属性の要素数が POSITION と違えばその属性を捨てて既知の差
  (範囲外読みの防止。既存の NORMAL / TEXCOORD_0 も同じ規則)。
- 既定マテリアル(`DefaultMaterial.slang`)も baseColor / alpha に頂点カラーを掛ける(glTF のマテリアル省略 = 白 × COLOR_0。
  頂点カラーを持たないメッシュは白なので従来と同じ)。
- テスト(RendererTests `MeshVertexAttributes.*` 10 件 + `MeshletVisBufferGbvTest.GBufferEmissiveAoAndUnlitEncodedByBothWriters` の追加分、
  C# `ImportedMeshGeometryTests` / `GltfMaterialGraphTests` / `MaterialCompilerTests` / `MaterialCookerTests` の追加分):
  - 簡約で色を見ないようにすると、粗い段に残る縞の頂点が減って落ちる(`SimplificationKeepsColorFeatures`。色を見る > 色を見ない × 2 の
    相対比較。2026-10-02 の実測 382 → 70 は継ぎ目を Protect で固定していた当時の値。2026-10-12 に色の重み `kColorAttributeWeight` を 0 にして
    79 vs 79 × 2 で落ちることを再確認 = `MeshletBoundaryPricing.md` §5.3 M5)。
  - (2026-10-12 追加。§2.5 の継ぎ目の契約。2026-10-13 から D2' は opt-in なので、このテストは `discontinuityBound = Full` を明示して
    その経路を見る)`MeshletCookTest.DiscontinuityDeviationEntersStepError`: 平らな格子の中央の色の島(6×6 セル。
    境界は位置を共有し色だけ違う複製)が段ごとに縮んで消えるとき、境界線が動いた / 消えたグループの段の誤差 ≥ テストが自前で測った境界線の
    ずれ × 0.9。`max(…, discontinuityDeviation)` を外すと落ちる。`MeshletCookTest.MeshoptAttributeErrorEntersResultError`: 疑似乱数の頂点カラーの
    板を `meshopt_simplifyWithAttributes` に直接掛け、色の重み 0.5 の `result_error` が属性なしの 100 倍超(重み 0 は 2 倍以下)= 属性の飛びが
    返り値に入る。色の重みを 0 にすると落ちる。
  - リゾルブの色の結線・ラスタの UV1 の結線を外すと、G-Buffer の値が 0.75 / 0.375 ずれて落ちる。
  - 頂点ごとに違う値の補間(「頂点 0 だけ読む」で落ちる)・UV1 の微分(0 にすると落ちる)・リゾルブとラスタの一致。
  - `MeshletVisBufferTest.MaskedRasterReadsVertexColorAndUv1`: マスク経路へ色 / UV1 が届く(色を渡さないと落ちる)。
- 実装レビュー: Codex `Saved/CodexReview/vertex-color-uv1-impl/`(境界外読み・マテリアル省略・テストの検出力・int を修正)。
