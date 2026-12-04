# デカール(マテリアルのグラフで作る G-Buffer デカール)

状態: 段 1 実装(2026-10-09)。Venice への適用(§4)は配置まで。既定のデカールマテリアル(§3.5)は未。

## 1. 目的と範囲

デカールの見た目を、表面と同じマテリアルのグラフで作れるようにする。今のデカールは「テクスチャ 3 枚(色+形のアルファ・法線・ORM)+
色味・不透明度」の固定の式で、UV の加工(アトラスの切り出し)・テクスチャの組み合わせ・パラメータで式を変えることができない
(UE の Venice のデカール 280 個 = 汚れ・水たまり・アーチの影が写せない。UeSceneComparison_Findings.md F-025)。

- 今回(段 1): **G-Buffer デカールのまま**、デカールをマテリアルで描く。DBuffer は入れない。
- 将来(段 2): DBuffer(フォワードの面 = 半透明・水にも効かせる、法線を圧縮前で混ぜる)。段 1 のデカールのマテリアルの書き方は
  段 2 でも変えない(出力 = 色・不透明度・粗さ・金属・法線)。
- 将来(段 3): 数千個が要るときの速い経路(アトラス+クラスタ)を、既定のデカールマテリアル専用に足す。

## 2. 今の作り(2026-10-09 時点)

- `DecalComponent`(Engine): テクスチャ 3 本・extents(半分の大きさ)・tint・opacity・縁と角度のフェード・sortOrder。投影はローカル -Z。
- `DecalRenderBinder`(RenderIntegration/Binders/VolumeBinders.cpp): テクスチャを bindless SRV に解決して `DecalFeature` へ。
- `DecalFeature`(Renderer): `GpuDecal`(112B)の詰め合わせ。sortOrder 昇順。
- `DecalNode`(AfterGBuffer, 10。Shadow の後・SSAO の前)→ `DecalPass`: 法線と深度をコピー → 箱を 36 頂点のインスタンス描画。
  カメラの外の組 = 表面 + 深度テスト(早期棄却)、内の組 = 裏面 + テストなし。RT0(色)・RT2(粗さ・金属)はアルファブレンド、
  法線はコピーを decode → lerp → encode で全書き(圧縮した法線はハードウェアで混ぜられない)。RT3(発光)は触らない。
- 使っているテスト・サンプルのレベルは無い(ノード一覧・結線の数・ショーフラグの参照だけ)。

## 3. 設計

### 3.1 マテリアルの種類「デカール」

- `MaterialBlendMode` に `Decal = 5` を足す(C# `MaterialBlendMode.cs` と C++ `MaterialProduct.h`。wire は u8)。
  SingleLayerWater と同じく「描く経路を決める種類」をこの列挙で表す(別の欄 = ドメインを新設しない。既存の分岐がすべてここを見るため)。
- 出力ノードで使えるピン: **Base Color・Alpha(不透明度。半透明と同じピン)・Roughness・Metallic・Normal**。ほかのピン(Emissive・WPO・Subsurface など)を
  つないだらコンパイルエラー(黙って捨てない)。シェーディングモデルは見ない(デカールは受ける面のモデルを変えない)。
- **つないでいない出力は書かない**(UE と同じ意味論): 色をつながなければ色は変えない、粗さも金属もつながなければ RT2 は変えない、
  法線をつながなければ法線は変えない。コンパイラが「書く出力」の印(`DecalWrites`: 色 / 法線 / 粗さ・金属)を出し、cook がデカールの
  PS の引数に焼く。シェーダはつないでいない分の混ぜる量を 0 にして返す(PSO は 1 マテリアルにつき 2 本 = 外・内の組)。
  粗さと金属は G-Buffer2 の RG を一緒に書く = どちらかだけをつなぐと、つないでいない方はピンの既定値で書く(既知の近似)。
  何も書かないグラフ(色・法線・粗さ・金属のどれもつないでいない)はエラー。書く組は生成ソースに `// BlendMode: Decal Writes: n`
  として入る(組が違えば PS が違う = SourceHash も違う)。
- 不透明度 = Opacity 出力 × 縁のフェード × 角度のフェード × コンポーネントの opacity × tint.a。

### 3.2 デカールのマテリアルが受ける文脈(SurfaceContext)

| 文脈 | デカールでの値 |
|---|---|
| UV0 | 箱の投影の UV(ローカル x, -y → [0,1]。今と同じ。v は下向き) |
| 位置(ワールド) | 深度から復元した受け面の位置 |
| 法線(ワールド) | 受け面の法線(コピー)。Normal 出力は**デカールの基底**(右・上・投影の逆)の接線空間 |
| 接線フレーム | デカールの基底(Transform Vector の World ⇔ Tangent もこれ) |
| Object Position / Bounds | デカールの中心 / 箱(中心 0・半分の大きさ = extents) |
| Per-Instance Random | デカールごとの種(エンティティの識別から。メッシュと同じ規則) |
| Vertex Color | **デカールの tint**(UE の Decal Color ノードに当たる。専用ノードは足さない) |
| 視線・時刻・露出 | 表面と同じ |

画面の微分(mip の選択)は、ピクセルシェーダの暗黙の微分を使う(今と同じ。深度の段差の縁は粗い mip になりうる = 既知の制約)。

### 3.3 cook と PSO

- C#: `MaterialBake` が Decal のマテリアルに対して `ComposeDecalShaderSource`(テンプレート `ZnShaders.Shading.DecalMaterial` の
  `DecalMaterialPixelStage<M>`)で `PsMaterialDecal` だけをコンパイルする(G-Buffer・影・VisBuffer の各段は作らない)。
- 製品: **既存の `forwardShaderChunk` にデカールの PS を入れる**(SingleLayerWater と同じ方式。製品のレイアウトは変えない)。
  ResMaterial は Decal のとき forward chunk だけを要求する(半透明・水と同じ forward-only の契約。`IsDecal()`)。
- PSO: `MaterialVertexPath` に `DecalOutside` / `DecalInside` を足す。VS はエンジンの箱の VS(今の `VsDecal`)を共有。状態は今の
  `DecalPass` の 2 本と同じ(外 = 表面・深度 GreaterEqual・読み取り専用 DSV / 内 = 裏面・テストなし。RT0/RT2 = アルファブレンド・
  RT2 の書き込み RG・法線 RT1 は全書き)。シェーダは cook 済みなので、実行時に初めてコンパイルするものは増えない。

### 3.4 実行時

- `DecalComponent`: テクスチャ 3 本をやめ、**マテリアル 1 本**(`TResourcePtr<ResMaterial>`)にする。extents・tint・opacity・フェード・
  sortOrder は残す。使っているレベル・テストが無いので、古い欄の読み替え(移行)は作らない。
- 結線: `DecalRenderBinder` が `MaterialBindingCache` でマテリアルを解決し、デカール用の結線(PSO 2 本・パラメータのオフセット)を受ける。
  マテリアルが Decal でない / 未解決 = そのデカールは描かない(未解決は読み込みを要求して Ready で引き直す。メッシュと同じ流れ)。
  Decal でないマテリアルは警告を 1 回出す。
- `GpuDecal`: テクスチャの SRV 3 本 → マテリアルのパラメータのオフセット・種(Per-Instance Random)に替える(112B のまま)。
  PSO は CPU 側の並び(`DecalFeature::PackedPipelines`)に持つ。同じ sortOrder の中は PSO でまとめて並べる(順は元々決まっていない)。
- メッシュにデカールのマテリアルを貼っても、メッシュの経路の PSO が無いので描かれない(G-Buffer・影・半透明のどのリストにも載らない)。
- `DecalPass`: 今の 2 組(外・内)の中を、sortOrder を保ったまま「同じマテリアル(PSO)が続く区間」に分け、区間ごとに PSO を替えて
  インスタンス描画する(区間の先頭 index は今の firstDecal 定数)。違うマテリアルの重なりの順も保たれる。
- 法線の重なり: 今と同じ近似(コピーが起点 = 先に描いた別のデカールの法線は見えない)。段 2(DBuffer)で解消する。

**テクスチャストリーミング(2026-11-29)**: デカールはメッシュのインスタンスではないので、メッシュの見積もりには載らない。binder が
マテリアルの結線からストリーミング対象のテクスチャ一覧(`MeshMaterialBinding::streamingTextureSrvs`)を `DecalDesc` へ写し、
`TextureStreamer::AccumulateDecals`(ビューごと。`RenderViewport` がメッシュの見積もりの直後に呼ぶ)が箱の画面上の大きさから要求を出す:
箱の一番近い点までの距離で画面上の 1 m のピクセル数を出し、UV の 1 単位 = 箱の幅と高さの大きい方として掛ける。視錐台の外は
`r.Streaming.HiddenScale` 倍(メッシュと同じ)。マテリアルの中のタイリング(UV の倍率)はメッシュと同じく掛ける
(`DecalDesc::streamingTextureInvUvScales`)。遮蔽は見ない。
それまではデカールのマテリアルに一覧が作られず(結線がデカール・水・半透明で早く抜けていた)、デカールのテクスチャは一番粗い常駐 mip
(2048² で 128〜256 px)のまま写っていた。Venice(デカール 280 個)の実測: c01 で常駐 +5.4 MB・c02 で +8.3 MB、デカールのテクスチャは
mip 3〜4 → 0〜4。**水・半透明のマテリアルは今も一覧を作っていない**(結線の早い抜けと焼き直しの経路の両方が除外している = 見積もりからの要求が
出ないことはコードで確定。画が実際に粗くなっているかは未確認)。

### 3.5 既定のデカールマテリアル(未実装)

今の「テクスチャを貼るだけ」の手軽さを残すため、エンジンのコンテンツに `M_DefaultDecal`(色 + 形のアルファ・法線・ORM の 3 枚を
テクスチャパラメータに持ち、今の固定の式と同じ見た目)を置く。テクスチャを替えるだけなら MI を作る。

## 4. Venice のデカール(F-025)への適用

- 書き出し: `ue_export.py --decals-only` → decals.json(ワールド行列・decal_size・マテリアル・sortOrder)・decal_materials.json・
  decal_textures.json。グラフに埋め込まれた水たまりのマスクは `ue_export_textures.py`。
- マテリアル: `apply_zen_decals.py`。`m_Decal_01_01`(UV = UV0 × スケール + オフセット、色 = テクスチャ × Decal Color(= Vertex Color)、
  粗さ = R^c × b、不透明度 = A^c × m)と `m_Puddle_01_01`(色 0.03、粗さ = (1 − マスク) × 0.05、不透明度 = saturate(マスク × 2))を
  グラフに写し、MI ごとに <folder>/decals/M_<MI> を作る。鏡映のデカール用に u を左右反転して引く版 `_MirrorU` も作る。
- 配置: `place_zen_decals.py`(レベルの "UeDecals" の下へ 1 個 = 1 エンティティ)。写し方は **1 m 四方の同じ平面に UE と Zen で
  デカールを置き、向きの分かる画像を貼って撮り比べて確かめた**(2026-10-09。`ue_capture.py --spawn-decal`):
  - UE の DecalComponent: 投影はローカル +X、UV の u = ローカル +Z・v = ローカル +Y、`decal_size` は半分の大きさ(cm)。
  - Zen: 投影はローカル -Z、u = ローカル +x・v = ローカル -y。
  - → Zen の x = UE の Z、y = −(UE の Y)、z = −(UE の X)(UE → Zen の軸の入れ替え (x, z, y) を通したワールドの向き)。
    extents = (decal_size.z, .y, .x) × 軸のスケール / 100。位置 = (x, z, y) / 100。
  - 鏡映(負のスケール。Venice では 34 / 280)は、u の軸を反転して回転に直し、`_MirrorU` のマテリアルを使う。
  - UE のデカールは縁で薄めないので、縁のフェード 1 cm・角度のフェード 85〜90°にする。
- 1 個ずつ CLI(`level entity create` + `level set` × 2)で置くので、4 万 4 千エンティティのレベルでは 280 個に 30〜40 分かかる。
  まとめて作る操作(Operations)を足すのが本筋(未)。

## 5. 検証

- C#: Decal のマテリアルが `PsMaterialDecal` だけを出す / 使えないピンはエラー / 書く出力の印 / 製品の blendMode と chunk。
- C++(GPU、RendererTests `DecalMaterialTest`。テスト用マテリアル = Passes/DecalTest.slang): 床の上に、色だけ・粗さだけ・法線だけを書く
  デカールマテリアルを置き、デバッグ表示(ベースカラー・粗さ・法線)で G-Buffer を読み返して
  「箱の中だけ・書く出力だけが変わる」こと、2 つの別のマテリアルのデカールの重なりで sortOrder の後勝ちになること、カメラが箱の中でも描けることを見る。
  わざと「つないでいない出力も書く」ように壊すと落ちることを確かめる。
- RenderCheck: デカールを置いたシナリオを足す(段 1 の終わり)。
- 目視: Venice の区画 1 で UE と比べる。

## 6. やらないこと(段 1)

DBuffer・フォワードの面へのデカール・発光(RT3)・デカールのレイヤー(受ける面の選択)・クラスタ化・メッシュデカール。
