# Megascans 統合の計画(エンジン側)

Quixel Megascans(Bridge / Fab)のアセットを **人が取り込み、AI(MCP)や配置グラフがそのまま使える形にする**ための、エンジン側の統合設計。
取り込み(ダウンロード・ライセンス)は人が Bridge / Fab で行う(有料アセットを含むため自動化しない)。エンジンは「Bridge が書き出したフォルダ」を
1 コマンドで Zen のアセット群(StaticMesh + Texture + Material + 配置レイヤーの種)に変える。UE の Bridge プラグイン(Megascans → UE の
マテリアル自動生成・LOD・インポスタ・コリジョン)に当たる部分。2026-09-27 起草・未実装。

真実の隣: 取り込みの枠組み = `ZenEditor.Core/Assets`(`IAssetImporter` / `IAssetImportService`・[[editor-asset-import]])、FBX = `Zen-Fbx2Asset` +
`SceneAssetPipeline.CreateMaterialsAsync`(マテリアルグラフの自動生成)、テクスチャ = `TextureCompression`(BaseColor/NormalMap/PackedMask …)、
配置 = ProceduralLandscape.md §5〜§7・§13.15、植生 = Foliage.md(葉カード LOD・八面体インポスタ)。

## 1. Bridge の書き出しの形(入力の契約)

Bridge の「Export」(Custom Socket / ローカル書き出し)は、アセットごとに 1 フォルダを作る。実装時に **実物の json を読んで確定する**が、
形は概ね次(3D アセット / 3D 植物 / サーフェス / デカール / 岩・崖の Mid/High tier):

| 要素 | 例 | 備考 |
|---|---|---|
| メタ | `<id>.json`(`name`, `id`, `type`(3d / 3dplant / surface / decal / atlas)、`meshes[].lods[]`、`components[]`(`type`=albedo/normal/roughness/ao/displacement/opacity/translucency/metalness/cavity…, `uris[]`)、`meta[]`(tier / size / tags) | 型・スロット・LOD の**唯一の真実**。ファイル名からの推測はしない |
| メッシュ | `<name>_LOD0.fbx` … `_LOD5.fbx`(3D)、植物は `Var1_LOD0.fbx` … + `Billboard` | LOD ごとに別 FBX。植物は variation × LOD |
| テクスチャ | `<name>_<res>_Albedo.jpg` / `_Normal_LOD0.jpg` / `_Roughness.jpg` / `_AO.jpg` / `_Displacement.exr` / `_Opacity.jpg` / `_Translucency.jpg` / `_Cavity.jpg` | 解像度は書き出し設定(1K〜8K)。法線は LOD ごとに別のことがある(`_Normal_LOD0`)|
| 既存の取り込み(参考) | `/Game/Huge_Icelandic_Lava_Cliff_siEoZ_Mid/`(手で FBX + PNG を取り込んだもの。§13.9 の実機で使用) | 今は FBX ノード分割 + マテリアル自動生成のみ(LOD / Displacement / AO は未) |

## 2. 取り込みの結果(出力の契約)

`<Content>/Megascans/<type>/<name>_<id>/` に:

| 出力 | 中身 | 既存の仕組み |
|---|---|---|
| `SM_<name>.znasset`(StaticMesh) | LOD0 のメッシュ(頂点はノードローカル)。**明示 LOD は取り込まない**(Zen はメッシュレット DAG の連続 LOD = `MeshletCullInfo`。植物だけ Foliage の葉カード LOD + インポスタを cook が作る)。コリジョン = `CollisionDefault` Auto(CoACD 凸分解)、崖/岩は `UseComplexAsSimple` | `Zen-Fbx2Asset` / `StaticMeshAsset` |
| `T_<name>_<map>.znasset`(Texture) | Albedo = BaseColor(sRGB, BC7)/ Normal = NormalMap(BC5)/ **ARM パック**(R=AO, G=Roughness, B=Metalness → `PackedMask`。無いチャンネルは白/黒定数)/ Opacity = PackedMask(1bit 化しない・§texcook)/ Displacement = R16 or BC4(`TextureCompression.Displacement`= 新設。地形の表面変位バッファ・POM 用)/ Translucency = PackedMask | `TextureCompression`・`TexCook`(BC4/1bit は既存) |
| `M_<name>.znasset`(Material) | グラフ自動生成: Albedo.RGB → BaseColor、Normal → Normal、ARM.G → Roughness、ARM.B → Metallic、ARM.R → AO(**Output.AmbientOcclusion ピンを足す**)、Opacity → Masked + OpacityMask、Translucency → SubsurfaceColor(植物 = Foliage/TwoSided)、Displacement は `MaterialParameterCollection` かピンで後段(POM / テッセレーションは未) | `SceneAssetPipeline.CreateMaterialsAsync` の一般化(`MaterialGraphBuilder`= 役割 → ピンの表) |
| `MI_<name>_<variant>`(MaterialInstance) | 植物の variation / 岩の色替え | `MaterialInstance` |
| `PL_<name>.znasset`(PlacementLayer / BiomeAsset の種)| `species[] = { SM_<name>(variation 分), weight }`・`footprintMeters` = メッシュの AABB・`collider` = Sphere/Box(AABB から)・`placeRules.alignToNormal`(岩 = 0.7 / 植物 = 0.2)・`viability` = 既定グラフ(傾斜 × Density 属性)| §5.2 `PlacementLayer`・§13.11 名前付き属性 |
| `ImportRecord` | ソース = Bridge フォルダ(`SourceRef` NamedRoot "Megascans")+ json のハッシュ → 再取り込み(同名 = GUID 引き継ぎ)| `AssetImportRecord` |

- **サーフェス**(surface)はメッシュ無し = Material + Texture のみ。地形の `TerrainLayer`(地表マテリアル層。§3)へ「Megascans サーフェスを層 N に割り当てる」まで一気に(`terrain.layers --set <name> --material M_<name>`= 既存 op に `--material` を足す)。
- **デカール**(decal)は `DecalComponent` 用マテリアル(Masked + 法線)。

## 3. 実装の段(小さく、確かめながら)

| 段 | 内容 | 確認 |
|---|---|---|
| 1 | `MegascansImporter`(`IAssetImporter`。`CanImport` = フォルダ内に `<id>.json`)+ json の型付き読み(`MegascansManifest`)。テクスチャの役割 → `TextureCompression`、ARM パックの合成(CPU・`ZenEditor.Image`)| 単体テスト: 実物 json(手で取り込んだ 1 アセットを fixture に)→ 期待するアセット群と役割 |
| 2 | `MaterialGraphBuilder`(役割 → ピン。既存 FBX/glTF の生成もこれに寄せる)+ AO ピン + Masked/Translucency | golden: 生成グラフ → Slang → cook が通る |
| 3 | 3D / 3dplant / surface / decal の 4 型を通す。植物 = variation × LOD0 → `AggregateLod`(葉カード)+ インポスタ焼き | 実機目視(Sponza 級の 1 シーンに 3 種) |
| 4 | op `megascans.import <folder> [--into /Game/Megascans] [--layer]`(headless。EditorOwnsWrites)+ `megascans.list <libraryRoot>`(Bridge ライブラリの索引 = json を走査して type/tags/tier で検索。**AI が「岩を 3 種」と探せる**)| `TerrainOperationsTests` と同型の契約テスト・MCP から `megascans_list` → `megascans_import` → `terrain.volume --attribute Ecotope` → `bake-placement` の一連 |
| 5 | Terrain パネル / コンテンツブラウザの D&D(フォルダを落とす = 段 4 と同じ経路)| — |

- 決めていないこと: Displacement の用途(地形の表面変位バッファ §9 L7 の書き手にするか、POM か)。ARM のチャンネル順(UE の慣例 = R:AO G:Roughness B:Metallic に合わせる)。高解像度(8K)のミップ/ストリーミング(§13.16 基盤)。
- やらないこと: Bridge との socket 連携(Bridge 側のプラグイン開発)、ライセンス管理、自動ダウンロード。

関連: ProceduralLandscape.md §13.15(配置の入力語彙)/ Foliage.md / AgentOperations.md(op の判断軸)。
