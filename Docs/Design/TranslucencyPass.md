# Zen 半透明描画パス(Translucency)設計

作成: 2026-08-22
動機: エフェクトシステム(EffectSystem.md §6-1)の前提工事。ただし**エフェクト専用に矮小化しない**:
半透明マテリアルのメッシュ(ガラス/水面/ホログラム等)と VFX スプライトが同じパスに乗る。

---

## 1. 現状(基準線)

- Deferred 固定: G-Buffer 3枚 → DeferredLighting。`MaterialBlendMode` は **Opaque / Masked のみ**
  (MaterialProduct.h)。半透明の受け皿が存在しない。
- `DrawListTag` は固定 enum(DrawList.h)。feature が提出しパスが消費する形は確立済み。
- `RenderPipeline::Render()` のステージ列(RenderPipeline.cpp)で、**ラスタで SceneColorHdr へ
  描ける最後の位置は AddSkyAndCloudPasses 後〜AddTemporalPasses 前**(TAA/Bloom の出力は
  CS 出力で RTV が無い — DebugSpherePasses に同じ制約の前例と注釈あり)。
- 雲・大気は専用パスで premultiplied 合成+雲は専用テンポラル解決を持つ。ここには触らない。

## 2. 決定(設計の核)

1. **DrawListTag に `Translucent` を1本だけ追加する。**
   Alpha / Additive / (将来の Premultiplied) はリストを分けず、**PSO のブレンドステート差として
   packet が運ぶ**。1リストである理由: 正しい絵はブレンド種別をまたいだ奥→手前の単一ソート列
   でしか得られない(additive と alpha が交互に重なるケース)。
   **前提工事は完了(2026-08-22): DrawListTagRegistry を実装済み**。固定 enum を廃し、
   タグ = registry(名前 StringId → index)payout のハンドル・mask = uint64(容量 64 = Atom 同値)。
   エンジン標準タグは `DrawListTags` 名前空間の extern const(コンパイル時チェックの合流点)、
   新規タグは各モジュールが `GetDrawListTagRegistry().AcquireTag` で増やす(RenderCore 編集不要)。
   境界テスト(64 個 payout+最終ビット Set/Has)含め全テスト green。
2. **パス位置 = スカイ/雲の後、DebugSphere/TAA の前。**
   `AddTranslucentPass(ctx)`: SceneColorHdr を RTV Load、SceneDepth を**深度テスト ON /
   深度書き込み OFF**(read-only depth)でバインドし、Translucent リストを消費する 1 ラスタパス。
   - 雲の後 = 地上のエフェクト/ガラスが雲より手前に正しく乗る。
   - TAA 前 = ジッタ座標のまま描き、TAA が平均化する(オーバーレイ系の unjittered 規約は
     「TAA 後に描くもの」の規約であり、ここには適用しない)。
3. **ソートは view 深度の遠→手前、packet 単位。**
   sortKey は複合キー **`invertedDepthBucket(上位 32bit) | stablePacketId(下位 32bit)`**:
   量子化深度が同値の packet 同士の順序を提出順で固定する(`std::sort` は同値順を保証しない=
   フレーム間で明滅し得るため。stable_sort でなく複合キーで解決)。
   粒度はサブメッシュ/エミッタ単位。**交差(OIT)は非目標** — 粒度内の交差は仕様として許容し、
   Weighted Blended / moment 系は需要の実証まで採らない。
4. **VisBuffer/meshlet 経路には載せない。**
   可視性バッファは不透明専用のまま。半透明メッシュは MeshFeature の legacy 直描き提出
   (`MaterialVertexPath::Standard` の VS)で描く。GPU カリングの恩恵は失うが、
   半透明は数が少なく深度書きも無いため割に合わない。
5. **ライティングは段階制。**
   - **Phase A(先行): Unlit/Emissive のみ。** 生成 PS はライトを読まない
     (VFX と自己発光系はこれで完結する)。
   - **Phase B: Forward+ lit。** DeferredLighting が使う ClusteredLightCulling の
     クラスタ/ライトバッファと IBL(probe/sky)・CSM を PS から SRV 参照して前方評価。
     工事の実体は (a) ClusteredLightGrid を AddLightingPass のローカルから FrameContext へ
     引き上げ、(b) DeferredLighting 内の CSM/IBL 評価を forward からも使える共有純関数
     (Slang モジュール)へ切り出し、の2点。パスの位置・リスト設計は変わらない。
6. **屈折(シーンカラー読み)は非目標**(将来: パス直前に SceneColorHdr をコピーして SRV 供給)。
7. **TAA との関係: velocity は書かない。** 背景の velocity で再投影されるゴーストは許容。
   問題化したら responsive AA(ステンシルで履歴ブレンド率を下げる)を後付けする。
   雲の専用テンポラルはこのパスへ統合しない。

## 3. マテリアル側の拡張

### MaterialBlendMode(wire = u8、追記のみ=互換)

```
Opaque = 0, Masked = 1, Translucent = 2, Additive = 3
```

- ブレンド式は固定する(**O3DE 監査(§8)を受けて premultiplied 一本に改訂・2026-08-22**):
  - 全半透明で **単一ステート: color = One / InvSrcAlpha(premultiplied)、alpha = Zero / One**
    (alpha は SceneColorHdr の既存値を温存)。Atom の透明標準(unlit/lit とも同式)と同一で、
    スカイ/雲が既に使う premultiplied 合成とエンジン内の規約が統一される。
  - 生成 PS 契約(テンプレートが強制。グラフ作者には見えない):
    **rgb は opacity 乗算済みで出力**。Translucent = alpha に opacity を出す、
    **Additive = alpha に 0 を出すだけ**。→ ブレンドステート差が消え **PSO 1 本**で両モードを描ける。
- Translucent/Additive のマテリアルは G-Buffer/リゾルブ/シャドウの各 chunk を焼かず、
  **Forward PS chunk(新設 Field)を焼く**: テンプレート `MeshMaterialForwardPixelStage<M>`
  (出力 = HDR color+alpha。Phase A は emissive/baseColor と opacity のみ評価)。
- MaterialProduct に `forwardShaderChunk` を追加(Field 追記。旧 cooked は再 cook で供給 —
  blendMode Field 7 のときと同じ運用)。
- **ロード契約はモード別**(現行 ResMaterial は pixelShaderChunk を無条件必須検証しており、
  焼かないとロード失敗する): blendMode を先に検証し、Opaque/Masked = G-Buffer PS 必須、
  Translucent/Additive = forward PS 必須(他方の chunk は不在が正)。
- **MeshMaterialBinding は `blendMode` と `forwardPipeline` を独立フィールドで持つ**
  (既存 `pipeline`(G-Buffer PSO)の意味を上書きしない=取り違え防止)。

### MaterialShaderCache

- `MaterialVertexPath` に **`TranslucentForward` を1本だけ追加**(premultiplied 統一により
  Alpha/Additive の PSO 差が消えたため。VS は Standard と共用、PSO ステート = premultiplied
  ブレンド+depth write OFF / GreaterEqual(reverse-Z)+**RTV は SceneColorHdr 1枚**)。
  キー構造(hash × path)は不変。
  既定 PSO は固定色の半透明(マゼンタ 50%)= バイトコード欠落でも描画は止めない。

### シャドウ/ピッキング/その他リストとの関係

- **シャドウ: 半透明はキャストしない**(ShadowDepth/ShadowDistance へ提出しない)。
  必要になれば per-material opt-in を後付け。
- **Picking: 提出するが専用 PSO が要る。** 現行の通常 picking PSO は G-Buffer が書いた
  SceneDepth との **depth EQUAL** で ID を通す(PickingPass.cpp)ため、深度を書かない半透明は
  同じ PSO ではほぼ全て落ちる。T0 は近似で行く: **opaque packet を先に、半透明 packet を
  遠→手前で後に実行し、半透明専用 PSO = GreaterEqual / depth-write OFF**(手前の半透明 ID が
  最後に勝つ=最前面選択)。交差制約は描画本体と同じ packet 粒度で整合。
  専用の深度/ID サブパス化は需要が出たら。SelectionMask は現行のまま提出(alpha 非考慮の形状ヒット)。
- **Velocity: 提出しない**(§2-7)。
- **Wireframe: 現状通り全ジオメトリ一律提出**(既に満たされる)。
- バッファ可視化(DebugView)は G-Buffer 生値表示なので半透明は写らない(仕様)。

## 4. パスとフレーム内の位置(実装形)

```
AddLightingPass
AddPathTracerOverride        … PT 有効時、Translucent はスキップ(PT が全経路描画)
AddSkyAndCloudPasses
AddTranslucentPass   ← 新設
AddDebugSpherePasses
AddTemporalPasses (TAA + Bloom)
```

- `TranslucentPass`(Renderer/Private/): 消費側パスの定石(EditorIconPass と同形)。
  builder: `UseColorTarget(SceneColorHdr, Load)` + `UseDepthTarget(SceneDepth, read-only)` +
  ソフト系のため **SceneDepth の SRV も同時 Read**。この組合せは**コード上成立済み**:
  RenderGraph は read×read を合法化し、`DsvRead | SrvPixel` を GenericRead として扱い
  (RenderGraph.cpp)、D3D12 側は DIRECT_QUEUE_GENERIC_READ へ変換+read-only DSV 記述子も
  生成済み(ConvertersD3D12.h / RhiTypes.h)。**T1 先頭でこの組合せの実機回帰テストを追加**する。
- **packet 付帯のリソース宣言**: Translucent リストは DrawPacket と並走して
  **`ResourceUse[]`(RGBufferHandle + access)** を運び、パスは builder で全 packet の
  use を RenderGraph へ宣言してから実行する(§6 の VFX 契約の土台。宣言が無い packet は
  従来どおり=メッシュ系は常駐バッファのみで宣言不要)。
- execute: `SortDrawList(Translucent)` 済みリストを順に `packet.Execute()`。
  パス側 set-once は無し(PSO/b1 は packet が運ぶ = GBuffer リストと同じ規約)。
- リストが空ならパス自体を積まない(全 view で恒常コスト0)。

## 5. MeshFeature の変更

- `NeedsDrawList` に Translucent を追加。収集時、サブメッシュの解決済みマテリアルが
  Translucent/Additive なら **GBuffer(および VisBuffer/meshlet 登録)から外して**
  Translucent リストへ提出する。
- **ソート深度の元 bounds**: 現行 `SubMesh` は index 範囲+materialSlot のみで AABB を
  持たない(StaticMeshRenderResource.h)。v0 は**メッシュ全体 bounds の中心**で代用し、
  本命は **cook 時に SubMesh へ bounds を追加**(wire 追記。CPU 再走査より cook が正)。
  v0 の粗さは次項の legacy 落ちと併せて実害を小さく保つ。
- **混在マテリアル(opaque と translucent が同居する)インスタンスは v0 では全体を
  legacy 提出へ落とす**(meshlet 常駐登録しない)。per-submesh の経路分岐は bounds 追加と
  同時に(混在の需要が実証されてから)。
- ShadowDepth/Velocity への提出も同時に抑止(§3)。
- meshlet 常駐(MeshletScene)への登録はマテリアル解決後に判定 — Masked が別経路に
  分岐している既存の判定点と同じ場所で分ける。

## 6. VFX との接続(EffectSystem.md 側)

EffectFeature は Translucent リストへ **DrawIndirect packet + `ResourceUse[]`** を提出する
(alive カウント参照の非インデックス描画)。DrawPacket が運ぶのは生の `rhi::BufferHandle`
だけなので、**RenderGraph 依存は packet 付帯の ResourceUse 宣言(§4)が担う** — これが無いと
同一グラフ内の GPU sim パスがカリングされ得る/UAV→IndirectArgs/SRV のバリアが張られない
(VisBufferPass が draw 前に `builder.Read(..., IndirectArgs)` を明示しているのと同じ要請)。
最低限の宣言 = **IndirectArgs**(引数バッファ)+ **SrvNonPixel**(VS の alive/属性 pull)+
PS が読むなら **SrvPixel**。sortKey はエミッタ bounds の view 深度。
パスは VFX を知らず、全 packet の use を機械的に宣言するだけ — これが「専用に矮小化しない」の具体形。

**実装(2026-09-23・EffectSystem.md §7)**: `ResourceUse[]` はまだ作っていない。EffectFeature はシミュレーションの最後に
「描画で読む状態(IndirectArgs / SrvNonPixel)へ遷移させるだけのパス」を置き、import の final 状態も同じにしている
(以後グラフ内で誰も触らない = 半透明パスは宣言なしで正しい状態を読める)。同じ要請の 2 例目が出たら `ResourceUse[]` に一般化する。

## 7. フェーズ

- **T0**: ~~DrawListMask 拡張~~(済: DrawListTagRegistry 実装・2026-08-22)→
  **ランタイム側実装済み(2026-08-22)**: Translucent タグ(Renderer 側 AcquireTag)+
  TranslucentPass + MeshFeature 結線(半透明サブメッシュの GBuffer/シャドウ抑止+複合 sortKey)+
  MaterialBlendMode 拡張(Translucent/Additive)+ forwardShaderChunk(Field 13)+
  モード別ロード契約(golden fixture 両言語更新済み)+ MaterialShaderCache `TranslucentForward`
  1 path(既定=マゼンタ 50%)。
  **cook 側も実装済み(2026-08-22)**: MeshMaterialForwardPixelStage(Slang テンプレート・unlit=
  baseColor+emissive×opacity・additive は alpha=0)+ MaterialBake の半透明分岐(forward PS のみ焼く・
  チャンク動的詰め: param=0/(WPO なら VS)/forward)+ エディタ enum(Translucent/Additive =
  DetailPanel 自動コンボ)+ unlit ピンのグレーアウト。**Translucent/Additive はソースへモードを
  焼き込み SourceHash を分離**(焼かないと同一グラフ両モードが hash 衝突 → PSO キャッシュが
  PS を取り違える)。インスタンス cook は親と同経路で自動対応。
  **残**: ResourceUse 宣言経路(VFX 合流時=T1 へ)/半透明 picking 専用 PSO/実機目視。
  実機確認 = マテリアルエディタで Translucent/Additive の球を Bistro に置き、
  奥→手前ソート・雲/スカイとの前後関係・TAA 下の安定性・クリック選択を目視。
- **T1**: **read-only depth + SceneDepth SRV 同時バインド → ソフトフェード供給(2026-09-23 実装。エフェクトのスプライトで実機確認)**。
  パス定数 b2 = `TranslucentPassConstants`(シーン深度 SRV・解像度)。EffectFeature 接続(EffectSystem E1 と合流)。
- **T2**: Forward+ lit(クラスタ/IBL/CSM の SRV 公開+lit テンプレート)。**実装済み(2026-10-02)**: Docs/Design/LitTranslucency.md
  (遅延と共有の照明部品・半透明の Unlit / 両面 / AO・パイプライン全体の一致テスト)。
- **T3**: 需要が実証されたら: 屈折用シーンカラーコピー / responsive AA / 半透明シャドウ opt-in。

## 8. O3DE(Atom)ソース突き合わせ監査(2026-08-22・E:\o3de @a8d3d35eba 2026-07-03)

**一致(ソースで確認済み):**
- パス順(MainPipeline.pass): DepthPre → MotionVector → LightCulling → Shadows →
  Opaque(Forward…**SkyBox は Opaque 親の末尾**)→ **Transparent** → DeferredFog →
  PostProcess(SMAA/**TAA**/DoF/Bloom/…)。= スカイの後・TAA の前。Zen §2-2 と同構図。
- 深度(Transparent_StandardLighting / UnlitTransparent .shader): **GreaterEqual +
  writeMask Zero** = reverse-Z の read-only depth。Zen の PSO ステートと完全一致。
- 単一 "transparent" DrawListTag に unlit / lit / tinted が全部載る(リストはブレンド種別で
  分けない)。Zen §2-1 と一致。
- TransparentPass(RasterPass)の入力 slot に TileLightData / LightListRemapped /
  各 shadowmap / BRDF LUT = **Forward+ のライトカリング構造を透明パスが SRV 共有**。
  Zen Phase B と同形。同時にこれが「compute 産物は消費パス側の scope attachment 宣言で
  依存を張る」方式の実例 = per-packet `ResourceUse[]` に直接対応物なし(機能的等価)の裏付け。
- transparent は motion vector を書かない(MotionVectorPass は透明を含まない)。Zen §2-7 と一致。
- `DrawListTagCountMax = 64`・`DrawListMask = bitset<64>`+registry(Limits.h / DrawList.h)。
  → **Zen も DrawListTagRegistry+uint64 mask(容量 64)を実装済み(2026-08-22)= Atom と同形**。
  残る差は refcount/Release を持たない点のみ(feature/パスの動的アンロード無しの意図的簡約)と、
  エンジン標準タグを `DrawListTags` の extern const で公開する点(名前文字列でなく
  コンパイル時チェックで合流する Zen 流。新規タグは AcquireTag で名前合流 = Atom と同じ)。

**監査で判明し設計へ反映した点:**
- **ブレンドは premultiplied(One / InvSrcAlpha)が Atom の透明標準**(unlit も lit も同式)。
  → §3 を改訂: Zen も premultiplied 一本に統一(Additive は PS が alpha=0 を出すだけ)。
  PSO が 1 本になり、スカイ/雲の premultiplied 規約とも揃う。
- ソート機構の差: Atom は sortKey と depth(float)を**別フィールド**で持ち
  `KeyThenReverseDepth`(key 同値内で奥→手前。tie-break は item ポインタ)。Zen の
  複合 uint64(深度上位+stablePacketId)は深度を最優先する分だけ透明の正しさに忠実で、
  key=0 運用の Atom と実質等価。変更不要。

**参考記録(採らないが存在は知っておく):**
- TintedTransparent は dual-source blend(BlendDest=ColorSource1)で色付き透過(ガラス)を
  実現。Zen で色付きガラスが要件化したときの参照先。
- DepthPassTransparentMin/Max: 透明専用の深度 min/max プリパス(DoF 等の後段向け)。
- **DeferredFog は Transparent の後**。Zen に height fog を将来入れるときは
  「半透明とフォグの合成順」を最初に決めること(この設計の非目標)。

## 9. 非目標(明示)

OIT(交差の正確解決)/ per-particle 全体ソート / 半透明の受影シャドウ高品質化 /
ディザ半透明(Dithered)による deferred 縮退。いずれも需要の実証まで作らない。

## 10. DOF 後の合成(分離半透明。2026-11-05)

### 問題
§2 の半透明は TAA / DOF / モーションブラーの前に SceneColorHdr へ直接重なる。半透明は深度を書かないので、DOF と MB は
その画素を**背景の深度・速度**で処理する = 手前の粒・火花・ガラス越しの表示が背景と一緒にボケたり流れたりする。

### 決定
- **マテリアル単位の opt-in**: 出力ノードの **Composite After DOF**(C# `MaterialOutputNode.CompositeAfterDepthOfField`)。
  Translucent / Additive のときだけ効き、cook は生成ソースを変えず product の **flags bit3**(`kMaterialProductFlagTranslucencyAfterDof`)へ載せる
  = SourceHash / PSO 共有は不変。ランタイム(`MaterialBindingCache`)は `MeshMaterialBinding::translucentAfterDof` を立て、
  forward / 粒の PSO を**層用のブレンド**で作る(`MaterialShaderCache::GetOrCreate(..., separateLayer)`)。
- **別のリスト**: `DrawListTags::TranslucentAfterDof`(Collect が常に集め・同じ sortKey で遠→手前ソート)。提出 = MeshFeature(半透明サブメッシュ)と
  EffectFeature(Renderer.Material にこのマテリアルを指定した粒。組み込みスプライトは常に DOF 前)。packet の **b1 は unjittered**
  (`RenderView::ViewConstantsUnjittered`)= TAA の後に合成するので、ジッタ入りで描くと層が毎フレーム ±0.5px 揺れる。
- **層**(`TranslucentPass::AddSeparateLayerPass`、成果 `SeparateTranslucencyProduct`): Translucent ノードが同じ位置(BeforeTransparents+20・同じ照明資源・
  同じ read-only 深度)で、SceneColorHdr と同じ形式の新しいテクスチャへ描く。クリア (0,0,0,1)。
  ブレンド = color One / InvSrcAlpha(premultiplied。§3 と同じ)、**alpha Zero / InvSrcAlpha** = a は層の透過率 Π(1 − opacity)。
  Additive は alpha 0 を出すので透過率を変えない(背景が暗くならない)。
- **合成**(`SeparateTranslucencyCompositePass`、PostProcess): DOF → MB の**後**・Bloom の**前**に `scene.rgb × layer.a + layer.rgb`
  (コンピュート。ポストの出力は UAV 専用で RTV が無い)。scene の alpha は素通し。
  - DOF / MB の後 = 層は背景の深度・速度で処理されない。層自身もボケず流れない(粒は「常に合焦・シャッター無し」= 一般的な妥協)。
  - Bloom の前 = 発光する粒はブルームに乗る。`r.Bloom.Async` のピラミッドは DOF 前の HDR から積むので、async 時は層の輝点はブルームに乗らない(既知)。
- **TAA を受けない**(ジッタ無しで描くので幾何エッジは AA なし)。ガラスのような大きな面には向かない = 既定は Off(従来どおり DOF 前)。
  粒・火花・小さな板に使う。

### 変更一覧
| 場所 | 変更 |
|---|---|
| `MaterialProduct.h` / `ResMaterial` | flags bit3 `kMaterialProductFlagTranslucencyAfterDof` / `TranslucencyAfterDof()` |
| C# `MaterialOutputNode` / `SlangMaterialCompiler` / `MaterialBake` / `MaterialGraphDocument` | Composite After DOF(半透明だけ bit3。保存の写し) |
| `MaterialShaderCache` | `separateLayer`(PipelineKey に加える。alpha = Zero / InvSrcAlpha) |
| `MeshMaterialBinding::translucentAfterDof` / `MaterialBindingCache` | forward / mirrored / 粒 3 種の PSO を層用で作る |
| `RendererDrawListTags::TranslucentAfterDof` / `CollectNode` / `DrawListsProduct::translucentAfterDof` | 収集・ソート・コピー |
| `MeshFeature` / `EffectFeature`(`SetRendererMaterial(..., afterDof)`)| リストの振り分けと unjittered の b1 |
| `TranslucentPass::AddSeparateLayerPass` / `TranslucentNode`(Produces SeparateTranslucency) | 層の生成 |
| `Post/SeparateTranslucencyCompositePass` / `Passes/SeparateTranslucencyComposite.slang` / `PostProcessNode` | 合成 |

### 検証
- `PostProcessPassTest.SeparateTranslucencyCompositeBlendsLayerOverScene`: クリア値の画素は scene 素通し、透過率 0.5 + 0.25 の画素は
  白 → 0.75 / 黒 → 0.25、alpha 素通し。
- C# `MaterialCookerTests.Cook_WritesProductFlags_TwoSidedAndUsesSubsurface`: Translucent + Composite After DOF で bit3、Opaque では載らない。
- `MaterialProductBlobTest.FlagBitsMatchCookWriter`: bit3 = 0x8 とビットの非重複。
- RenderCheck の既存シナリオは Composite After DOF のマテリアルを持たないので、層は作られない(= 従来と同じ絵)。

### 残
MB だけ除外して DOF は受ける、の分離(今は 1 つの選択)。層への TAA(reactive mask と一緒に検討)。半透明の屈折(§7 T3)。
