# glTF Feature Tests — 正解用のステージ(レベル)と取り込み

Khronos の glTF 2.0 サンプル(Feature Tests)を Sandbox に取り込み、1 モデル = 1 レベルの「正解用のステージ」を作る。
RenderCheck がこれらのレベルを撮影して描画の回帰を検出する(将来の正解画像 = §7 の土台)。2026-10-01 起草。

## 1. 対象と除外

| 区分 | モデル(サンプルのフォルダ名) |
|---|---|
| 対象(機能テスト) | AlphaBlendModeTest, BoomBoxWithAxes, MetalRoughSpheres, MetalRoughSpheresNoTextures, MultiUVTest, NegativeScaleTest, NormalTangentTest, NormalTangentMirrorTest, OrientationTest, TextureCoordinateTest, TextureLinearInterpolationTest, TextureSettingsTest, VertexColorTest, ClearCoatTest, EmissiveStrengthTest, EnvironmentTest, TextureTransformTest, UnlitTest(18) |
| 対象(実アセット。2026-10-02 追加) | ABeautifulGame(多数のテクスチャ付き PBR。ガラスの駒だけ transmission)、GlamVelvetSofa(sheen・specular・variants)、LightsPunctualLamp(KHR_lights_punctual)、MaterialsVariantsShoe(variants の既定マテリアル)、SheenCloth(sheen = 布)、ToyCar(clearcoat・sheen・texture_transform の組み合わせ)(6) |
| 除外(ゲーム制作に合わない) | AttenuationTest・TransmissionTest・DragonAttenuation・MosquitoInAmber(KHR_materials_transmission / volume = 屈折と体積吸収の物理透過が見た目の主役)、IridescenceDielectricSpheres・IridescenceLamp・IridescentDishWithOlives(KHR_materials_iridescence = 薄膜干渉 + 透過)、SpecGlossVsMetalRough(KHR_materials_pbrSpecularGlossiness = 廃止された旧ワークフロー) |

実アセットは「対応済みの機能が組み合わさっても崩れないか」と「未対応の拡張(sheen・specular・ライト・バリアント・透過)が
既知の差として報告されるか」を見る。マテリアルの外に載る拡張(KHR_lights_punctual・KHR_materials_variants)も
Gltf2Asset がシーンの既知の差として報告する(2026-10-02。それまでは黙って捨てていた)。

サンプルの置き場所は環境ごとに違うので、コード・スクリプトに固定パスを書かない。取り込みスクリプトは
**引数 `-SamplesRoot`(`.../glTF-Sample-Models/2.0`)** で受け取り、無ければ何が無いかを出して失敗する(環境変数では渡さない)。

## 2. モデルが使う機能と、Zen の対応(2026-10-01 調査)

| 機能 | 使うモデル | エンジン | インポータ(Gltf2Asset → manifest → SceneAssetPipeline) |
|---|---|---|---|
| 係数 × テクスチャ(baseColor・metallic・roughness・normal scale) | ほぼ全部 | ○(Multiply ノード) | ×(テクスチャがあると係数を捨てる・normal scale は警告) |
| alphaMode MASK + cutoff | AlphaBlendMode, TextureLinearInterpolation | ○(Masked・Opacity Mask・Clip) | ×(警告して不透明) |
| alphaMode BLEND | AlphaBlendMode, ClearCoat | ○ 不透明と同じ式で照らす(2026-10-02。LitTranslucency.md)。半透明のクリアコートは未対応 | × |
| doubleSided | 多数 | ○(TwoSided。2026-10-01: 保存で TwoSided が消える不具合・cook 産 PS の裏面法線・鏡映リゾルブを修正) | × |
| emissive(+ KHR_materials_emissive_strength) | BoomBox, MultiUV, TextureLinearInterpolation, EmissiveStrength, ClearCoat | ○ G-Buffer3(段 3・GBufferEmissiveAoUnlit.md) | × |
| occlusion テクスチャ | AlphaBlendMode, NormalTangent(Mirror) | ○ Ambient Occlusion ピン・G-Buffer3 a(段 3) | × |
| KHR_materials_clearcoat | ClearCoat | ○ ShadingModel=ClearCoat(量・粗さ。**専用法線は未実装** ClearCoat.md) | × |
| KHR_texture_transform | TextureTransform | ○(UV の算術ノード) | × |
| サンプラ(wrap / filter) | TextureSettings ほか | ○ U/V 別のアドレス・Nearest(2026-10-01。Texture Sample の Sampler Override V / Sampler Filter) | × |
| TEXCOORD_1 | MultiUV | ○ 追加の頂点属性ストリーム(2026-10-02。VertexColorUv1.md)。UV1 の法線マップの接空間は UV0 基準(既知の差) | ○ |
| COLOR_0 | VertexColor | ○ 同上。Base Color / Alpha × Vertex Color | ○ |
| KHR_materials_unlit | Unlit | ○ ShadingModel = Unlit(段 3) | × |
| 負スケール・鏡映 | NegativeScale, NormalTangentMirror | ○(巻き順反転 PSO・tangent w) | ○ |
| KHR_materials_sheen | SheenCloth, GlamVelvetSofa, ToyCar | × | ×(既知の差) |
| KHR_materials_specular | GlamVelvetSofa | × | ×(既知の差) |
| KHR_materials_transmission(一部の部品) | ABeautifulGame, LightsPunctualLamp, ToyCar | × 対象外(§1) | ×(既知の差) |
| KHR_lights_punctual | LightsPunctualLamp, GlamVelvetSofa | ○(ライト Entity) | ×(既知の差。ライトは取り込まない) |
| KHR_materials_variants | MaterialsVariantsShoe, GlamVelvetSofa | —(既定のマテリアルだけ) | ×(既知の差) |

## 3. 段階

| 段 | 中身 | 状態 |
|---|---|---|
| 1 | 取り込み操作(§4)・インポータの拡張(§5 の「インポータだけで済むもの」)・18 レベル・RenderCheck シナリオ(§6) | **この文書で設計** |
| 2 | 正解画像の仕組み(RenderCheck の `golden` 検査・更新と承認の流れ。RenderCheck.md §8) | 未 |
| 3〜 | エンジン機能(各段で設計 → Codex レビュー → 実装): 不透明のエミッシブ → AO → Unlit → サンプラ(U/V 別・Nearest)→ Lit な半透明 → 頂点カラー / UV1(頂点フォーマット改版・全再 cook) | エミッシブ・AO・Unlit・サンプラ・Lit な半透明・頂点カラー / UV1 済 |

エンジン機能が入るまでのモデルも、レベルとシナリオは段 1 で作る。差は §6.3 の「既知の差」に明記し、機能が入ったら外す。

## 4. 取り込み操作 `level.import-scene`(Headless)

```
zen --project Samples/Sandbox/Sandbox.znproj level import-scene <SourceFile> <Folder> [--name PL_X] [--replace] [--meters-per-unit S] [--no-environment] [--mesh-names-from-mesh]
```

手順(順序が契約):
1. **既存の判定を最初に行う**: `<Folder>/<name>.znasset`(レベル)か `<Folder>/<baseName>/`(生成物フォルダ)があり、`--replace` が無ければ
   何も変えずに失敗する。`--replace` なら既存レベルの AssetId を読んで控える(ここではまだ何も消さない)。
   生成物フォルダは操作の専有物(手編集を守る対象ではない)。再取り込みの部分マージ(`MergeReimport`)は使わない。
2. **一時フォルダで生成する**: `<Folder>/_staging_<baseName>/` へ `IAssetImportService.ImportSceneAsync` → `ISceneAssetPipeline.ComposeAsync`
   (エディタの Import Into Level と同じ経路。テクスチャ → マテリアル → メッシュ)。前回の失敗で一時フォルダが残っていれば先に消す。
3. エンティティの組み立ては **エディタの `ImportIntoLevelContribution.CreateEntities` と共有する純関数**へ切り出す:
   `SceneLevelComposer.Compose(manifest, rootName, meshIds, EntityFactory, IEntityIdAllocator) → Entity`(ルート = シーン名の Transform、
   ノードごとに Transform + StaticMesh(+ MeshCollider)/ Skinned + Animation、ライトの写し)。ID 採番はインタフェースで受け
   (エディタ = `EntityDocument.Allocate*`、操作 = 新しいアセット内の連番)、エディタは結果を `CreateEntity` 変更として適用する。
   **コンポーネントを作れない(スキーマ未整備)ノードがあれば、エディタは従来どおり飛ばして警告、操作は失敗にする**(黙って欠けた
   ステージを作らない)。
   戻り値は**親 → 子の順の作成リスト**(エンティティ・親 id・子の位置。エンティティは子を持たない)。エディタはこれを 1 件ずつ
   `CreateEntity` 変更として適用する(SceneSync は Created 1 件につき対象 1 体だけを Spawn するので、子付きの部分木を 1 回で入れると
   子がランタイムへ届かない)。操作は同じリストから木を組んでレベルに入れる。
   **メッシュ資産の名前**: 既定は「そのメッシュ(ジオメトリ)を最初に使ったノードの名前」(インポータが一意にしてある。DCC ツール由来の
   ソースはメッシュ名が自動名のことが多い)。`--mesh-names-from-mesh`(取り込みオプション `SceneImportOptions.MeshAssetNames = MeshName`)で
   「ソースのメッシュの名前」にする(マニフェストのノードの `meshName`。無ければノードの名前。同名の別ジオメトリには `_2`, `_3` …。
   `SceneMeshAssetNames`)。同じメッシュを多数のノードが使うシーン(UE からの書き出しなど)は、これを付けないと資産が配置物の名前になる。
   オプションは取り込みの記録に残るので、再取り込みは同じ名前の付け方になる(同じソースを `--mesh-names-from-mesh` 無しで取り込み直しても、記録された設定 = メッシュの名前のまま。操作のフラグは「メッシュの名前にする」だけで、ノードの名前へ戻すフラグは無い)。`meshName` を書くのは glTF のインポータだけ(FBX は未対応 = ノードの名前)。
4. 環境: 標準の環境エンティティ(§4.1)を足す。`--meters-per-unit S` は glTF の単位変換(極小モデル用。cook 前の幾何に掛ける。§6.2)。
   名前(レベル・生成物フォルダ)は ContentDatabase の正規化規則で先に決め、`--name` が正規化で変わる名前なら拒否する。
5. 保存: `LevelAsset` を作り **`BindSchema(EntityFactory.Registry)` してから** `AssetSerializer.Write(asset, id)` →
   `IContentStore.TryWriteAsset`(`IAssetTools.CreateAsset` は使わない = 毎回新 ID・同名回避で別名になるため)。
   レベルはまず一時フォルダに一時の id で書き、検証(手順 6)が通ってから差し替える。
6. **検証**: 書いたファイルを読み直して Hydrate し、エンティティ数・StaticMesh 数・各メッシュ参照が解決できること・
   環境エンティティがあることを確かめる。食い違えば一時フォルダを消して失敗(既存のレベルと生成物は無傷)。
7. **差し替え**(検証の後だけ): 旧生成物フォルダと旧レベルを削除 → 一時フォルダを `<baseName>` へ改名(AssetId は変わらない)→
   レベルを最終パスに **控えた id(新規なら新しい id)** で書き、一時のレベルは消す。この区間で失敗しても、次の実行は控えた id を
   旧レベルからは読めないので、**id を復旧記録 `<Folder>/_replace_<name>.json`(一時フォルダとは独立)に何かを消す前に書き**、
   次の実行がそれを優先して使う。記録は差し替えが最後まで終わったときだけ消す(差し替え前の失敗では、前回から引き継いだ記録なら残す)。
   manifest が求めるマテリアルが全部できていなければ失敗(保存に失敗したマテリアルは参照表に載らず閉包の検証で見えない)。
8. 応答: レベルのパス・メッシュ / マテリアル / エンティティ数・既知の差(`SceneAssetComposeResult.KnownGaps`)。既知の差は diagnostics の警告にも出す。

### 4.1 標準の環境
- DirectionalLight: 回転は固定(太陽高度 45°・方位はモデルの正面 +Z 側の斜め上)、その他はコンポーネント既定値。
- SkyAtmosphere: コンポーネント既定値(空の環境光を与える)。雲・フォグ・海は置かない(決定性。RenderCheck.md §2)。
- 値はコードの 1 か所(`SceneLevelComposer.StandardEnvironment`)に置き、変えたら全レベルを `--replace` で作り直す。

## 5. インポータの拡張(段 1)

### 5.1 manifest
`FbxSceneMaterial` に追加する。**解釈方式を明示する**: Gltf2Asset はマテリアルごとに `"materialModel": "gltf"` を書く。
キー無し(FBX)は従来の規則のまま(テクスチャがあればチャネルを直結・係数は使わない)= **FBX 経路は不変**。
FBX はテクスチャがあっても metallic 係数 0 を書くので、係数×テクスチャを共通化すると FBX の金属度が消える(FbxImportApi.cpp)。

| キー | 中身 |
|---|---|
| `materialModel` | "gltf" = glTF の意味(係数 × テクスチャ・下の全キー)。無し = 従来 |
| `baseColor[4]` | 係数の A(従来は RGB 3 要素。3 要素なら A=1) |
| `alphaMode`, `alphaCutoff` | "OPAQUE" / "MASK" / "BLEND"、cutoff(既定 0.5) |
| `doubleSided` | bool |
| `emissive[3]`, `emissiveStrength`, `emissiveTexture` | 係数・強さ(KHR_materials_emissive_strength。既定 1)・テクスチャ |
| `occlusionTexture`, `occlusionStrength` | 段 1 では運ぶだけ(エンジンに入口が無い = 既知の差) |
| `normalScale` | normalTexture.scale |
| `hasClearcoat`, `clearcoat`, `clearcoatRoughness`, `clearcoatTexture`(R)/ `clearcoatRoughnessTexture`(G)+ チャネル | KHR_materials_clearcoat |
| `unlit` | KHR_materials_unlit(段 1 は運ぶだけ) |
| `textures{<役割>: {texCoord, wrapS, wrapT, magFilter, minFilter, transform{offset[2], rotation, scale[2], texCoord}}}` | テクスチャごとのサンプラと KHR_texture_transform |
| `unsupported[]`(マテリアル・シーン) | インポータが運べなかったもの(他の KHR 拡張・COLOR_1 / TEXCOORD_2 以降・非三角形・sparse・スキン) |

### 5.2 テクスチャの同一性
glTF のサンプルは別モデルでも、同じモデル内の別ディレクトリでも同じ画像名を使う。従来の「レジストリ全体でファイル名の語幹が一致すれば
再利用」(SceneAssetPipeline)を `materialModel = gltf` では使わず、**その取り込みの中だけで「ソース画像のフルパス + 圧縮用途
(BaseColor / NormalMap / PackedMask)」が同じものを共有する**。既存のアセットは再利用しない(取り込み先は専有フォルダで、置き換えは丸ごと作り直す)。

### 5.3 グラフ(`materialModel = gltf`)
- BaseColor = 係数 RGB × テクスチャ RGB。Alpha = 係数 A × テクスチャ A → Masked なら Opacity Mask(Clip = alphaCutoff)、Translucent なら Alpha。
- Roughness = 係数 × テクスチャ G、Metallic = 係数 × テクスチャ B。
- Normal(scale ≠ 1 のとき Custom ノード): `t = tex.xy*2-1; z = sqrt(saturate(1-dot(t,t))); n = normalize(float3(t*scale, z));`
  Normal ピンへは `float3(n.xy*0.5+0.5, 1)`(Normal ピンは XY を復号して Z を再構成する = 正規化済みの n.xy を渡せば z = n.z が戻る)。
  scale = 1 はノードを挟まない。scale = 0 は平らな法線。
- Emissive = 係数 × 強さ × テクスチャ RGB(sRGB)× **発光単位**(`GltfMaterialGraph.EmissiveUnit`)→ Emissive ピン。
  発光単位: glTF の 1.0 = ステージの太陽(100,000 lx)が真上から照らす白い拡散面の輝度(100,000/π ≈ 31,831 cd/m²)= エンジンのエミッシブ約 0.477。
  エンジンの 1.0(≈ 66,700 cd/m²)を直接使うと、Unlit の色が日なたの白より明るく白飛びする。
- Occlusion = `1 + strength · (tex.R − 1)` → Ambient Occlusion ピン(Opaque / Masked。strength 0 は繋がない)。
- KHR_materials_unlit: 色 = baseColor × 発光単位 → Emissive ピン。Opaque / Masked は ShadingModel = Unlit(ライティング入力は使わない)。
  BLEND も Shading Model = Unlit(半透明の forward が emissive × opacity だけを出す。LitTranslucency.md §2.3)。
- ClearCoat: ShadingModel = ClearCoat、Clear Coat = clearcoat × tex.R、Clear Coat Roughness = clearcoatRoughness × tex.G
  (ピン既定値 1 / 0.1 に任せない)。専用法線は未対応(既知の差。ClearCoat.md)。
- BlendMode(MASK → Masked、BLEND → Translucent)/ TwoSided / OpacityMaskClipValue を設定。
- UV 変換(KHR_texture_transform。glTF の定義 `uv' = T·R·S·uv`、R の向きは仕様の行列どおり): Custom ノード 1 つで TextureSample の UV へ。
  向きは TextureTransformTest の緑 / 赤のマーカーで確かめる。
- サンプラ: wrapS → SamplerOverride(REPEAT=Wrap / CLAMP=Clamp / MIRROR=Mirror)、wrapT が違えば SamplerOverrideV(同じなら Inherit = U と同じ)、
  フィルタは mag = NEAREST かつ min = NEAREST_MIPMAP_NEAREST → SamplerFilter = Nearest(mip も最近傍)、min = NEAREST(mip 無し)→ NearestNoMips
  (Point + maxLod 0)。Nearest と Linear の混在(例: mag LINEAR + min NEAREST_MIPMAP_LINEAR)は表せないので Linear に寄せて既知の差を報告。
  product のテクスチャ表 Field 7/8(`addressOverrideV` / `filterOverride`)→ bind 時の動的サンプラ。
- 法線マップ: glTF は OpenGL 流(+Y = 画像の上)、エンジンの接線空間は +Y = +V = 画像の下なので、取り込み時に法線テクスチャの
  `Texture2DAsset.FlipGreenChannel` を立てる(cook で G を反転。テクスチャビューアの表示も同じく反転)。
- texCoord 1 は UV0 で代用し既知の差として記録(段 3)。

## 6. レベルと RenderCheck

### 6.1 配置
- `/Game/GltfFeatureTests/<Model>/`(取り込んだメッシュ・マテリアル・テクスチャ。操作の専有物)と `/Game/GltfFeatureTests/PL_<Model>.znasset`(レベル)。
- 生成スクリプト `Engine/Tools/RenderCheck/GltfFeatureTests/Import-GltfFeatureTests.ps1`: §1 の対象を順に `level.import-scene --replace`。
  Sandbox はリポジトリ管理外(.gitignore)なので、**レベルではなくこのスクリプトと設定がリポジトリの真実**。

### 6.2 カメラとスケール
- スクリプトが glTF を読み、既定シーンのノード階層を合成したワールド行列で、各 POSITION accessor の AABB の **8 隅**を変換して
  集計する(負スケール・回転があるので min/max の 2 点だけでは誤る)。Gltf2Asset と同じシーン選択・階層合成。
- 最大辺が 0.5 m 未満のモデルは `--meters-per-unit` で最大辺 2 m 前後へ拡大する(BoomBox 2.6 cm・MetalRoughSpheresNoTextures 6 mm は
  ニア面に掛かり、ルートで後から拡大すると cook の溶接・量子化で幾何が潰れる)。AABB もその倍率で扱う。
- 撮影の投影条件を固定する: `camera.set x y z 0 0 60`(yaw 0 = −Z 向き・pitch 0・**FOV 60° を明示**)、撮影寸法はシナリオの
  `resolution`(1280×720)。距離 = 横・縦それぞれの半幅が FOV に収まる距離の大きい方 + 手前側の奥行き、の 1.15 倍。ニア面との余裕も確認する。

### 6.3 シナリオ `gltf-feature-tests.json`(形式 version 2)
RenderCheck のシナリオ形式を **version 2** に上げる(ランナーは 1 と 2 を受理し、それ以外は拒否):
- 撮影ごとの `level`(省略 = シナリオの `level`)。存在しないレベル・空文字は起動前に失敗。解決後のレベルを report.json の撮影ごとに記録。
  repeat 撮影も同じレベル。
- 撮影ごとの `knownGaps`(文字列配列。report.json に載せる。合否には使わない)。
- シナリオの `resolution`([幅, 高さ])。撮った画像の寸法が違えば失敗(カメラの構図を計算した前提が崩れている)。
- version 1 のシナリオに version 2 のキーがあれば拒否(古い形式で黙って無視されない)。

撮影と検査(モデルごと):
- `<Model>`(通常の絵・VisBuffer)・`<Model>_legacy`(`r.VisBuffer=0`)・`<Model>_clusters`(ビューモード 15 = クラスタ表示。
  背景は一定色)。アルベド表示は背景に空が映るので占有の比較に使えない(2026-10-01 実測で全モデル 95.6% = カメラ向きの差しか測れていなかった)。
- 共通の `empty_clusters`: 任意のレベルでカメラを上空から真上へ向けたクラスタ表示 = 背景だけの絵(`nonBlackExempt: true`)。
- 検査: `similar(<Model>, <Model>_legacy)`(メッシュレット経路が描き落としていない)/
  **`differs(<Model>_clusters, empty_clusters, minChangedRatio)`(変化率 = モデルの画面占有率。空のステージなら落ちる)**。
- 検出力(段 1 の完了条件): わざとモデルを消した負例(`-ScenarioPath` で `<Model>_clusters` のカメラを空へ向けた
  シナリオ)で、**report.json の該当 `differs` が失敗している**こと(撮影の失敗・非黒検査で落ちたのではないこと)を確かめる。
  取り込み操作で全ノードのコンポーネント生成を失敗させると操作が失敗することも確かめる。
- 正解画像との比較(`golden`)は段 2。

## 6.4 段 1 の結果(2026-10-01)
- 18 モデルすべてを取り込み・cook・撮影できた。`gltf-feature-tests` は全 36 検査 PASS(73 撮影・約 6 分)。
  - メッシュレット経路とレガシー描画の差: 変化 0〜1.2%(MetalRoughSpheres の 1.2% が最大。上限 12%)。
  - 画面占有率(クラスタ表示と空だけの差): 8.7%(BoomBox)〜53%(TextureTransform)。下限 5%。
  - 負例: UnlitTest のカメラを空へ向けると占有の `differs` が 0.67% で失敗(撮影・非黒検査ではなく対象の検査で落ちる)。
- **見つけて直した不具合**: 鏡映(det<0)インスタンスの法線が内向き(Material.slang・VisBufferResolve.slang が余因子行列 det·M^-T を
  そのまま使っていた)→ NegativeScaleTest の負スケールの白い球が暗い。det の符号を掛けて修正(テスト
  `MeshletVisBufferTest.MirroredInstanceNormalMatchesUnmirrored`。修正を外すと落ちることを確認)。
  共有シェーダの変更はマテリアルの cook 済み DXIL に入るので、レベルの cook し直しが要る。
- 極小モデル(BoomBox 2.6 cm・MetalRoughSpheresNoTextures 6 mm)はルートを拡大しても cook で幾何が潰れる(球が多面体になる)→
  取り込みの単位変換(`GltfImportOptions.MetersPerUnit` → Gltf2Asset `--unit-scale`。操作の `--meters-per-unit`)で cook 前に拡大する。
- TextureTransformTest: オフセット・回転(向きを含む)・スケール・全部の 4 種とも緑のマーカー = KHR_texture_transform の式は正しい。
- 既知の違い(不具合ではない): NegativeScaleTest の「back」列のチェックが暗い = カリングで消えた板が影を落としている
  (影の描画は片面の布などの影を落とすため両面。設計上の選択)。
- 露出: `r.AutoExposure.Compensation=2`(標準の環境の太陽 100000 lux・自動露出なしで見やすい明るさ)。

## 6.5 段 3: エミッシブ・AO・Unlit の結果(2026-10-01)
- エンジン: Docs/Design/GBufferEmissiveAoUnlit.md(G-Buffer3 = RGBA16F・Unlit = baseColor.a 224・AO は SSAO と min)。
- 既知の差から「不透明のエミッシブ」「occlusionTexture」「KHR_materials_unlit」が消えた。BLEND の差は文言を実態(拡散照明のみ)へ。
- `gltf-feature-tests` は全 36 検査 PASS(メッシュレット経路とレガシー描画の差は EmissiveStrength 0.000%・UnlitTest 0.000%)。
- 撮影は `Saved/GltfFeatureTests/01_emissive_ao_unlit/`(段 1 は `00_before/`)。

## 6.6 目視で見つけた不具合の修正(2026-10-01)
- **両面が効かない**: `MaterialGraphDocument.ToGraph` が出力ノードの TwoSided を写していなかった(保存で消える)。全 [ZnProperty] の往復テストを追加。
- **レガシー経路の両面の裏面が暗い**: cook 産 G-Buffer PS のエントリが `isFrontFace = true` 固定の版を呼んでいた → `SV_IsFrontFace` を渡し、固定版を削除。
- **鏡映インスタンスの両面の裏面**: VisBuffer リゾルブの表裏判定に行列式の符号が無かった(GPU テスト `TwoSidedBackFaceNormalFacesCameraInBothWriters`)。
- **法線マップの向き**(NormalTangent / NormalTangentMirror): 緑チャネル反転(上記 FlipGreenChannel)。
- **片面の板が影を落とす**(TextureSettings single-sided・NegativeScale back): RenderPipeline.md §2-1-i。
- **U/V 別のラップ・Nearest**(TextureSettings の t 列): 上記サンプラ。
- **TextureCoordinateTest の灰色の背面板**: 両面マテリアルだった(両面の修正で表示)。
- **OrientationTest**: 生成スクリプトのカメラを斜め(方位 35°・仰角 30°)に(`$cameraOrbits`)。
- 撮影: `Saved/GltfFeatureTests/02_doublesided_normalmap_fixes/`・`03_sampler_shadow_fixes/`。残る差 = 頂点カラー・UV1(VertexColor / MultiUV)、
  Lit な半透明(鏡面なし)、クリアコート専用法線。

## 7. 採らないもの
- Khronos のサンプルビューアの画像(各モデルの `screenshot/`)を合否にすること: 環境光・トーンマップ・露出が違う(RenderCheck.md §7)。
  人が並べて見る参考に留める。
- 除外した 4 モデル(§1)の機能をエンジンに足すこと。
