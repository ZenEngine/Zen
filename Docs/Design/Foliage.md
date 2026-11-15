# Foliage(植生)実装計画

状態: **実装中(2026-09-06)**。M0 計測済 / M1・M2・M3・M4(グローバル風)・M5(cook 側)・M7(GPU 直書き散布)実装済 / M6・M8 未。各段の契約・検証・罠を固定する。

## 0-1. 進捗(実装済みの契約)

| 段 | 状態 | 実体 |
|---|---|---|
| M0 | 済 | `RendererTests` `FoliageMeshletTest.*`(合成木 = 幹 2304 tri + 葉 quad 6000 枚)。**計測**: 既定簡約は葉が中間段で 100% のまま最粗段で 0.4% へ消える(Prune の有無は無関係。孤立 quad の辺縮約は段階的に細れない)。 |
| M5(cook) | 済 | `MeshletBuildOptions::aggregateGeometry`(C# `StaticMeshAsset.AggregateLod` → `ZenCookStaticMesh(meshletFlags bit0)`)。`MeshCook/Private/AggregateSimplify.cpp`: 連結成分分解 → 葉要素(≤12 tri)は貪欲最近傍ペアを面積等価の四角形へ統合(法線 = 面積重み主軸、UV = 大きい方の矩形)/ 幹・枝は通常簡約(Prune 無効)。誤差 = 重心移動量、段誤差は max(子, 今回)。結果: 葉面積 100% 維持のまま 12000 → 48 tri(T=0.4〜3.2 で単調減)。境界は全頂点で包み直す。**未**: 自動生成 Masked カード段 / メッシュレット影の Masked 対応。 |
| M1 | 済(実機目視未) | **TwoSided** = `MaterialProduct::flags` bit0(Field 14。ソース不変 = SourceHash/PSO 共有不変)→ `ResMaterial::TwoSided()` → `MeshMaterialBinding::twoSided` → raster PSO cull None(`MaterialShaderCache` キーに twoSided)/ VisBuffer は両面バケット(`MeshletScene::TwoSidedBucketMask`)を cull None の別 dispatch(`twoSidedPass`)で描く / SW ラスタは背面を v1↔v2 入替で描く / リゾルブは `gResolveTwoSided` で面法線 vs 視線により法線反転 / レガシー PS は `SV_IsFrontFace` + push `gMaterialFlags`(2026-10-01: cook 産 PS が表固定だった不具合を修正)/ 影は両面スロットだけ cull None(片面は表面だけ。RenderPipeline.md §2-1-i)。**Foliage シェーディングモデル** = `MaterialShadingModel.Foliage` + 出力ピン `Foliage Translucency`(既定 0.5)→ 生成ソースに `evalFoliageTranslucency` override → G-Buffer0 α ∈ [0.5, 0.75](`Shading/Foliage.slang`。肌は α < 0.5 へ狭めた)→ `DeferredLighting`/`SceneLighting` が太陽・ポイント・スポットで `FoliageTransmission`(背面光 × 視線一致ローブ × 透過量 × アルベド)を加算。環境光の透過は `FoliageAmbientTransmission`(裏側 −N で引いた拡散の基底 = GI ボリューム → 空 SH × 透過量 × アルベド × 0.4·4π/3 = 直接光の式の拡散部分を全球で積分した係数。AO を掛ける)。golden fixture 両言語更新済。**頂点属性ノードは未**(M4 の風はエンジン側なので不要になった。§M4 参照)。 |
| M3 | 済 | **SpeedTree 非依存で cook が導出する植生頂点ストリーム**(`FoliageVertexData` 8B = half3 要素重心オフセット / u8 位相 / u8 種別)。`BuildFoliageVertexStream`(全メッシュレット三角形の連結成分 → ≤12 tri = 葉、他 = 幹枝。統合四角形も葉)。`MeshProduct` Field 31/32(bulk 8)→ `RenderMeshView::foliage` → `StaticMeshRenderResource` が 16B パック VB の**末尾**へ追加しヘッダ +16 に offset。`FoliageMeshletTest.AggregateModeBuildsFoliageVertexStream`。 |
| M4(風) | 済(実機目視未) | **エンジン側の頂点プログラム**(マテリアル WPO ではない = SourceHash/PSO 不変、メッシュレット経路全消費者で同一評価)。`Scene/FoliageWind.slang` `ApplyFoliageWind`: 幹の曲げ(h²)+ 枝の揺れ(要素位相 + 幹距離)+ 葉の剛体回転(重心まわり)。インスタンスフラグ `kMeshletInstanceFlagFoliageWind`(0x20。常に moved)。`MeshletScene::SetFoliageWind` → 32B `FoliageWindGpu`(cur/prev 時刻)を `TGpuSceneArray` で GPU へ。消費: VisBuffer HW(opaque/masked/両面)・SW ラスタ・リゾルブ位置復元・meshlet 影・meshlet velocity(prev は prevTime で同式)・カリング球膨張(`FoliageWindBoundsSlack`。風の強さ・ガスト・インスタンス倍率・葉の大きさから決まる変位の上界 = 既定の風で半径の 6.93%、無風で 0。式と係数は `Scene/FoliageWindMath.slang` に変位の本体と並べて置く)。風で動くインスタンスは法錐(backface cone)カリングをしない(無風なら有効)。設計: `MeshletRevision.md` A2 / A3。風の値は**場面の設定**: `WindComponent`(Strength / Speed / Gust。風向は Entity の向き = 前方 −Z を水平面へ落とした向き)→ `WindRenderBinder` → `RenderScene::WindSettings`。部品が無い場面は既定の風(強さ 1・速さ 1・+X・ガスト 0.5 = 以前の CVar の既定と同じ)。2026-11-15 にグローバル CVar `r.Foliage.Wind.*` から移した(CVar は廃止。レベルごとに保存されず、全場面で同じ値になっていた)。**未**: 局所力(風テクスチャ)・別体シャドウ・レガシー raster 経路(風なし)・RT(静止)。 |
| M7(第 2 版 = GPU 直書き) | 済(実機目視未) | **CPU に木は 1 本も存在しない**(Horizon 型)。`MeshletScene::AcquireGpuInstanceRange`(連続スロット範囲を末尾へ予約。スロットテーブルは範囲で 1 組、`SlotMeta::gpuRange` で CPU 再利用から保護、容量 = count × 予約数。CPU ミラーは常にゼロ)→ `FoliageFeature`(Renderer)が `Passes/FoliageScatterGen.slang` を毎フレーム dispatch し、1 スレッド = 1 セル = 1 スロットで 128B `MeshletInstanceGpu` + 80B prev レコードを UAV 直書き(棄却セルはゼロ = 空き)。配列の再確保/全量アップロードで範囲がゼロに戻っても次フレームで復元される契約。GPU シーン配列は `UnorderedAccess` 付きに。格子・ハッシュ・CPU 参照実装は `RenderCore/FoliageScatterGen.h`(Engine と Renderer が共有)、`RendererTests` `FoliageGpuScatterTest` が実 GPU で **CPU 参照とセル単位一致**(位置 1e-4・スケール・ヨー)と解放後の容量復帰を固定。高さ場は結線層(`FoliageScatterRenderBinder`)が地形を散布範囲だけ R32F(1m 格子・≤512²)へ焼いて渡し、CS が双一次 + 中央差分法線で接地/傾斜制限。`FoliageScatterComponent` の見え方(Outliner に 1 個・選択は散布全体)は不変。(以下 2026-09-06 追加分は次行以降) |
| M7 追加(選択/密度/フェード/タイル/ペイント) | 済(実機目視未) | **選択アウトライン**: GPU 範囲は selected を持たないので `FoliageFeature::SetSelected`(pickingId 集合)→ `SelectionOutlinePass` の `CsSelectionMaskFromVisBuffer` が VisBuffer payload の pickingId を照合してマスク化(`OutputNode::MakeVisBufferSelectionMask`)。**密度マップ**: `FoliageScatterComponent::_densityMap`(ResTexture)→ binder が SRV 化 → CS が散布正方 [中心±半径]² を [0,1]² に写し R = 採用確率(salt 5 のハッシュと比較)。**距離間引き/ディザ**: `cullDistance`/`fadeWidth` → フラグ bit 8..15 のフェード閾値 → HW ラスタ PS discard / SW ラスタ画素スキップ(`Scene/FoliageFade.slang`。深度も payload も書かれない = 後段に穴なし)。**カメラ追従タイル**: `generationRadius` > 0 でワールド格子の原点をカメラ中心へ毎フレーム更新(セル座標はワールド固定 = 同じ木は同じ場所)。**ペイント植生**: `FoliagePaintedComponent`(`{x,y,z,yaw,scale}`×N を ZNPROPERTY で永続化)→ Upload 常駐の元バッファ → 同じ生成 CS の元バッファモードが同じ範囲へ流す(フェード/風スケールは共通)。`EngineTests` `FoliageScatterTest.*`(生成円・密度)/ `RendererTests` `FoliageGpuScatterTest.PaintedSourceAndCullDistance*`。**未**: エディタのブラシ UI(コンポーネントの配列編集のみ)。 |
| M8(プロファイル) | 済 | 種類差は散布側のパラメータだけ: `windStrengthScale`/`windSpeedScale`(フラグ bit 16..23 / 24..31 に 8bit = n/64。0 = 1.0)を CS が載せ、`FoliageWind.slang` が per-instance に掛ける。木 1.0 / 低木 0.6 / 草 1.5 のような差はコンポーネント値で表す。 |
| M6(八面体インポスタ) | 済(実機目視未) | **焼き**: `FoliageFeature` が独立の `MeshFeature`+`MeshletScene` に木 1 本を恒等で置き、上半球 hemi-octahedral 8×8 方向(`FoliageImpostorCellDirection`)から正射影(`FoliageImpostorViewProj`: reverse-Z・板の直径 2r が [-1,1])で既存 VisBuffer 経路(cull→HW ラスタ→リゾルブ)を回し、`Passes/ImpostorBake.slang` `CsImpostorBakeCopy` が 128² タイルをアトラス(albedo RGBA8 α=被覆 / 法線 RG16F oct = 木ローカル)へ写す。1 フレーム 16 方向 = 4 フレームで完成、完成までは第 2 範囲をゼロ埋め(メッシュで描く)。アトラスはメッシュ単位で共有(refCount)。**描画**: 散布ごとに **第 2 範囲**(unit quad・`Masked`+`TwoSided`・境界球は木のもの・フラグ `kMeshletInstanceFlagImpostor` 0x40)。頂点フック `Scene/FoliageImpostor.slang` `ApplyImpostorVertex` が全メッシュレット消費者(HW opaque/masked・SW・リゾルブ位置復元)で quad をカメラ正対の板へ写し UV を視線方向セルへ(`MeshletScene::SetImpostorView` = メインカメラ + 分割数)。マテリアルは `Passes/ImpostorResolve.slang`(`zen-impostor-mask`/`zen-impostor-resolve`。ヨーは quad 法線から復元して焼いた法線を回す)。**切替**: 生成 CS が `impostorDistance` ± `impostorFadeWidth`/2 でメッシュ範囲↔インポスタ範囲へ書き分け、帯では同じ閾値で **補完ディザ**(インポスタ側はフラグ bit7 `kMeshletInstanceFlagInvertFade` = IGN ≥ t を残す)。`RendererTests` `FoliageGpuScatterTest.ImpostorRangeBakesAtlasAndSwitchesFarCells` / `FoliageImpostorMath.*`。**未**: インポスタの影(Masked = メッシュレット影対象外)・視差/画素深度なし(1 枚板)・影/プローブビューもメインカメラ基準の板・アトラス mip なし。
| M2 | 済(実機目視未) | 2D テクスチャに **mip チェーンが初めて入った**(従来 cooked は mip0 のみ)。`TextureCook/MipChain.h`(2x2 ボックス・sRGB は線形平均・法線は再正規化)+ `MipGenMode::PreserveAlphaCoverage`(mip ごとに「α ≥ しきい値」比率が mip0 と一致する最小スケールを二分探索。**目標以上**へ倒す = 消える方向には縮めない。次段は未スケールから生成)。texcook `--mipgen none|average|coverage --alpha-coverage t`、C# `MipGenSettings.PreserveAlphaCoverage` + `TextureAsset.AlphaCoverageThreshold`。ランタイム: `ResTexture::MipCount` → `TextureRenderResource::Create(mipCount)` が mip 毎に密パックを分割アップロード(BC は 4 未満も 1 ブロック)。`EngineTests` `MipChainTest.*`。**ツールスタンプ変更で全テクスチャが再 cook される**(初回起動が重い)。 |

背景の調査は `HorizonZeroDawn_GraphicsGap.md` §2-2/§2-3/§3。

## 0. 決定事項

| 論点 | 決定 | 理由 |
|---|---|---|
| 全体方針 | **配置・風・シェーディング = Horizon 系 / ジオメトリ表現 = Zen の meshlet VisBuffer** | 両者は別レイヤー。Nanite Foliage の新規性はジオメトリ表現だけで、配置/風/透過は Horizon の資産 |
| 木の表現 | **近〜中景 = 不透明ハイポリ(実ポリゴン葉)**。中景以降 = cook が自動生成する Masked 葉カード LOD。遠景 = 八面体インポスタ | Masked は SW ラスタ不可・メッシュレット影不可(§1)なので、不透明化で両方の穴を避ける。ボクセル遠景は作らない |
| 低木 / 草 | Masked 葉カードのまま。プロファイル(風のバネ・LOD 段数・消え方)だけ木と分ける | 画面占有率が高く幾何葉の利点が薄い。草は板数枚 |
| SpeedTree | **ランタイム SDK は入れない**。Modeler は FBX+頂点属性規約で受ける 1 入力 | 離散 LOD 前提の SDK は meshlet と噛み合わない。Decima / UE5(Nanite 以降)と同じ位置 |
| アルファ | Alpha-to-Coverage は不採用(MSAA 無し)。**カバレッジ保存 mip を先に**、SDF は任意の cook 選択肢 | mip で葉が痩せる問題はカバレッジ保存だけで大半解決。SDF はしきい値の使い分けが要るときに |
| PCG | 汎用 PCG グラフは作らない。**出力契約(インスタンス列)と入力契約(WorldData 2D 層)だけ先に切る** | 後から PCG を「密度マップ生成ツール」として差し込める |
| PCG(改訂 2026-09-14) | バイオーム recipe(viability 式)+ WorldData + 二層配置(木/岩 = セクタ焼き・草/フィラー = GPU 実行時)を `ProceduralLandscape.md` で設計。`FoliageScatterComponent` は Runtime tier のプリセット 1 レイヤーとして同経路へ | AAA の共通項(重い物は焼く・軽い物は実行時)に合わせた |
| PCG 実装(2026-09-15) | `FoliageFeature` に **sourceMode 2(焼き込み 16B レコード)/ 3(Runtime tier = footprint 格子 × viability 命令列)** を追加。`PlacedInstancesComponent`/`BiomeComponent` の結線層が同じ範囲直書き経路へ流す(CPU に個体なし)。詳細は `ProceduralLandscape.md` §9 L2〜L4 | 配置の供給元が増えても描画側(カリング/LOD/風/インポスタ/選択)は 1 経路のまま |
| 順序 | 見た目を先に固定し、配置の大量化・ストリーミングは後段(`visual-first-then-optimize`) | |
| 供給形 | **HISM 相当(CPU の行列配列)は作らない**。GPU 生成 → `MeshletScene` の予約範囲へ 128B レコードを直書き | GPU シーン + GPU カリング + クラスタ LOD は既にある。欠けていたのは供給側だけで、CPU 個体を経由しない方が短い(2026-09-06 決定) |

## 1. 土台と制約(2026-09-06 時点の実装)

- **クラスタ LOD DAG は cook・runtime とも稼働済**: `MeshCook/Private/BuildMeshlets.cpp`(Nanite 型 DAG、`kSimplifyTargetRatio=0.5`)+ `Passes/MeshletCull.slang`(`clusterLodEnabled` / `lodPixelThreshold` による per-cluster cut)。ハイポリ木の連続 LOD はこの上に乗る。
- **`meshopt_SimplifyPrune` が有効**(`BuildMeshlets.cpp:319`)。小さな非連結成分を削除する = 葉を消す。植生では致命的なので M0 で最初に検証する。
- **Masked の制約 2 点**: (a) SW ラスタは Masked を描かない(`VisBufferSwRaster.slang:97`。マスク評価はラスタ PS の契約)。(b) メッシュレット影は Masked 非対応(`MeshletShadowPathSupported`。Masked を含むインスタンスの影はレガシー経路が描く)。→ 大量の Masked 木は影で破綻する。不透明化の主因。
- **`MeshletInstanceGpu` は 128B 凍結契約**(cooked resolve DXIL と共有)。per-instance の seed / 風位相 / フェードは入れられない → `MeshletInstancePrevGpu` と同じく**並列配列**で足す(§M4)。
- **マテリアル頂点ステージ**: `Shading/Material.slang` `MeshMaterialVertexStage` が `evalVertex(...).positionOffsetOS` を加算。`VertexContext` は positionOS/normalOS/uv0/time のみ。頂点色・インスタンス情報・追加ストリームは無い。cooked は `vertexShaderChunk`(Field 12)。
- **マテリアルノード**: 頂点属性系ノード無し(TextureCoordinate/Time/TextureSample/Vector/Math/If/StaticSwitch/Custom/WaterInfo)。`MaterialBlendMode` = Opaque/Masked/Translucent/Additive/SingleLayerWater。TwoSided 無し(PSO の cull は固定)。
- **シェーディングモデル**: G-Buffer0 α の枡に肌 SSS が入っている(`SubsurfaceScattering.md`)。Foliage 透過モデルはここへ追加。
- **テクスチャ cook**: `ZenEditor.Texture/TextureAsset.cs` `MipGenSettings` = FromTextureGroup/SimpleAverage/Sharpen/NoMipmaps。mip 生成は `TextureImporter.cs`。
- **地形**: `TerrainAsset`('TRRN')= 高さ + MaterialID(R8)+ 層 ≤4。WorldData 層(密度マップ)を載せる器はまだ無い。
- **窓なし描画**: `AssetThumbnailSubsystem`(描画 → readback → IPC)。インポスタ焼きの土台。
- **任意頂点属性**: `MeshDescriptor::CustomAttributes(MeshElementKind)`(`MeshAttributeSet`)。植生の階層データはここに載せ、cook で追加ストリーム化する。
- **風**: 汎用風フィールドは無い(海洋の風パラメータと雲の `wind` は各系ローカル)。

## 2. マイルストーン

依存: M0 → M1/M2(独立)→ M3 → M4 → M5 → M6 → M7 → M8。M1 と M2 は並行可。各段は単独でエディタ実機確認できる粒度にする。

### M0. 検証スパイク(ハイポリ木を今の経路に通す)

目的: 「不透明ハイポリ木 + 既存 DAG」の成立可否を、コードを書く前に数字で確定する。
- 入力: 実ポリゴン葉の木 1 本(数十万三角形。SpeedTree Modeler / Blender の Sapling 等。ライセンス確認不要なフリーアセットで可)を FBX import → cook。
- 計測: (1) cook 時間と meshlet 数・DAG 段数、(2) `meshopt_SimplifyPrune` **有効/無効**で粗 LOD の葉の残り方(ビューモード = LOD 段 / 三角形密度)、(3) 距離 10/30/100m で画面上の葉の抜け(スクリーンショット比較)、(4) メッシュレット影の描画コスト。
- 判定: 粗 LOD で「木が透けて骨になる」なら M5 の集合体簡略化が必須。ならなければ M5 は Masked カード LOD だけに縮む。
- 成果: 本書 §1 に計測結果を追記。コード変更は Prune のオン/オフ切替(cook 設定)だけに留める。

### M1. マテリアル基盤(小・独立)

- **TwoSided**: `MaterialProduct` にフラグ(Field 14 予定)+ C# `MaterialAsset` プロパティ。PSO の cull を None に。法線規約は 2 種を `TwoSidedNormalMode`(Flip = 幾何的に正しい反転 / ViewFacing = ビュー空間 Z の abs。草・樹冠向け)。VisBuffer リゾルブは `SV_IsFrontFace` 相当が無いので、三角形 ID から幾何法線とビュー方向の符号で裏表を決める。
- **Foliage シェーディングモデル**: G-Buffer0 α の枡に `Foliage` を追加。追加出力 = 透過量(Translucency Amount)。`DeferredLighting.slang` で背面光(wrap + 視線と光の一致項 × 透過量 × albedo)。肌 SSS と同じ分岐点に入れ、Default 経路のコードは不変。
- **頂点属性ノード**: `VertexColorNode` / `VertexNormalNode` / `ObjectPositionNode` / `WorldPositionNode` / `PerInstanceRandomNode`。`VertexContext` を拡張(color0 / positionWS / instanceRandom)。頂点色は 16B パックに枡が無いので、**追加ストリーム**(M3 の植生ストリームと同じ機構)として cook が出す。無いメッシュは既定値。
- 検証: 既存の golden fixture(両言語)更新。RendererTests に TwoSided の裏面法線テスト。エディタ実機で葉板 1 枚の背面光。

### M2. テクスチャ cook(小・独立・C# 完結)

- `MipGenSettings.PreserveAlphaCoverage` を追加 + `AlphaCoverageThreshold`(既定 0.5)。各 mip でしきい値超えテクセル比率を mip0 に一致させるスケール係数を二分探索(Horizon のヒストグラム法と同値)。
- 任意: `AlphaMode.SignedDistance` = α を距離場(8bit・広がり幅は設定)へ変換し、全 mip を距離場から再生成。カバレッジ補正は同じコードを通す。
- 検証: `ZenEditor.Tests` に「mip N のカバレッジ = mip0 ± 1%」の単体テスト。フェンス/鎖/髪にも効くので回帰確認。

### M3. 植生頂点規約とインポート

- **規約(`FoliageVertexStream`、cook 派生の追加ストリーム)**: 1 頂点 16B = 階層 (trunk/branch/leaf の 2bit) / 幹からの高さ正規化 u8 / 枝の根元からの距離 u8 / 葉の枝からの距離 u8 / 位相 u8 / 頂点 AO u8 / 枝方向 oct16 / 予備。頂点 index 並列(16B パック VB と同 index)。
- `MeshDescriptor::CustomAttributes(Vertex)` の**名前規約**を文書化(`zen:foliage:hierarchy` 等)。Fbx2Asset は SpeedTree Modeler の FBX 出力(風データを UV セット / 頂点色に焼く)からこの属性へ変換。Blender 等は同じ名前の属性を出せば無改造。
- cook: `RenderMeshData` に `foliageStreamChunk`。`MeshletInstanceGpu` は不変。ストリーム SRV は §M4 の並列配列(インスタンス側)ではなく**メッシュ側ヘッダ**(meshlet バッファ内の新セクション offset)で引く。
- 検証: MeshCookTests(属性 → ストリームの round-trip)。SpeedTree サンプル 1 本の import で全階層が埋まる。

### M4. 風とシャドウ

- **WindSystem**(Engine のサブシステム + Renderer の `WindFeature`): グローバル風(方向・強さ・ガスト)+ **局所力**(キャラクター等が書き込む速度場)。表現 = カメラ追従の 2D 風テクスチャ(RG16F 速度 + B 乱流、64m/512²、毎フレーム compute で移流・減衰)。まず 2D。3D は必要になったら。
- **`FoliageWind` ノード**(WPO 用の組み込み関数): 幹の曲げ(高さ²)・枝の揺れ(枝根元距離 × 位相)・葉の細動(3D ノイズ。`Core.Math` の既存ノイズを使う)。バネ係数は `VegetationProfile`(§M8)から。`VertexContext` に風テクスチャの SRV と `FoliageVertexStream` を追加。
- **カリング境界**: WPO 最大変位を cook 設定(`maxPositionOffset`)としてメッシュに持ち、`MeshletCull` の球半径へ加算。既存の Masked+WPO と同じ扱い。
- **per-instance 並列配列** `MeshletInstanceExtraGpu`(32B): seed(位相・色バリエーション)/ フェード係数 / 予備。`MeshletInstancePrevGpu` と同じ index。`PerInstanceRandomNode` の供給元。
- **別体シャドウキャスタ**: `RenderMeshData` に `shadowMeshletLodBias` + 「影は DAG の粗い段から cut を始める」で第 1 版とする(別メッシュを持たず、同じ DAG の粗い cut を影に使う)。風は影でも同じ WPO を評価(ズレ防止)。遠カスケードでは WPO を切るフラグ。
- 検証: RendererTests に風テクスチャの移流(CPU 参照)/ 境界膨張。実機: 木 1 本の揺れ・影の一致。

### M5. 集合体 LOD(M0 の結果で範囲確定)

- **Prune 無効**(植生 cook 設定 `aggregateGeometry=true` で `meshopt_SimplifyPrune` を外す。既定メッシュは現状維持)。
- **面積保存簡略化**: 通常の辺縮約では葉が縮んで消えるので、`aggregateGeometry` のときは段ごとに「近接する葉(連結成分)を k 個統合して 1 枚の四角形へ置換(投影面積の和と平均法線・平均 UV 中心を保つ)」を辺縮約の前に挟む。実装は `BuildMeshlets.cpp` の group 簡約ステップに差し込む純関数(`MeshCook/Private/AggregateSimplify.cpp`)。
- **Masked カード LOD(自動生成)**: 十分粗い段で葉群を「カード数枚 + 焼き込みテクスチャ(albedo/normal/α)」へ置換。cook 派生テクスチャは M6 の窓なし描画を使う。ここから先の段だけ Masked スロットになる(インスタンス単位の `kMeshletInstanceFlagHasMasked` は**段単位**へ細分化が必要 → 影の除外を cut 段で判定)。
- **メッシュレット影の Masked 対応**: depth-only MS + α 判定 PS のバケット dispatch(`MeshletShadowRaster.slang` に Masked 版)。これで `MeshletShadowPathSupported` の Masked 除外を外し、レガシー影経路への退避を無くす。低木・草にも効く。
- 検証: MeshCookTests(段ごとの投影面積が ±10% 以内)。実機: 100m で樹冠のシルエットが残る。

### M6. 八面体インポスタ

- cook 派生物 `ImpostorProduct`: 八面体 12×12 ビュー、各ビュー albedo(α)+ oct 法線 + 深度、BC7/BC5/BC4 のアトラス 2048²。焼きは `AssetThumbnailSubsystem` と同じ窓なし経路に `RenderImpostorMsg` を足す(エディタ cook 時)。CLI cook(`zen cook`)でも同じ経路(ヘッドレス GPU が要る = cook マシン制約を文書化)。
- **`ImpostorFeature`**: インスタンス列 → 1 枚板(視線に正対)を GBuffer に描く専用パス。3 近傍ビューの重み合成、深度書き込みで交差を正しく、風は板の頂点で幹曲げのみ。VisBuffer 外(通常ラスタ)。
- 切替: メッシュ cut が最粗段に達する距離で、ディザ(`PerInstanceRandom` × 距離)でクロスフェード。
- 検証: 実機で 200m の木を回り込んでもポップしない。

### M7. GPU プロシージャル配置

契約を先に切る。
- **出力契約 `FoliageInstanceStream`**: {assetId(種)、行列(TRS 圧縮 = 位置 f32×3 + 回転 quat snorm16×4 + 一様スケール f16)、seed u32}。手置き Entity・オフライン焼き・GPU 生成の 3 供給元が同じ列を出す。
- **入力契約 WorldData**: 2D 層(高さ・傾斜・水距離・**種ごとの密度マップ**・エコトープ ID)。密度マップは `TerrainAsset` に層として追加(第 1 版は R8 PNG ペイント持ち込み。ブラシ編集は Terrain M2 に相乗り)。
- **3 compute**: `FoliageDensity`(層 → 種ごと密度)→ `FoliageGenerate`(タイル内で決定的ディザ離散化。seed = タイル座標 × 種 × 格子 index のハッシュ。カメラを動かしても同じ個体)→ `FoliagePlace`(地形高さ・法線でスナップ、スケール/回転を seed から、距離で密度間引き)。タイル = 32m、カメラ周辺リング状に生成、外れたら解放。
- **投入**: 第 1 版は生成結果を readback して `MeshFeature::AcquireMesh` で CPU 投入(タイル単位。数千本まで)。第 2 版で `MeshletScene` に **GPU 直書き領域**(予約スロット範囲 + `MeshletInstanceExtraGpu` 同時書き)を足し、readback を無くす。128B レコードは GPU が組み立てる(cook 済みメッシュ側の offset 群はテーブルから)。
- 密度 LOD: 距離で密度を落とし、消える個体はディザフェード。木は M6 のインポスタへ、低木は沈み込み、草は地面へ押し込む。
- 検証: RendererTests に「同じタイル・同じ seed → 同じ列」(決定性)。実機: 1km² に木 5 万本 + 低木 50 万 + 草でフレーム時間を計測(数値は本書へ追記)。

### M8. 種類別プロファイルと接地

- `VegetationProfile`(アセット or マテリアル側の設定): Trees / Plants / Grasses / Special。風のバネ(硬さ・振幅・階層数)、LOD 段数、消え方(Impostor / SinkIntoGround / DensityCull)、接触フェード、衝突(木 = 幹カプセル / 低木 = 無し + 押し分け / 草 = 無し)。
- 草: カメラ傾け・地面追従(地形高さテクスチャ参照)・距離で頂点を地面へ。
- 接地: 地形との深度差で根元 α フェード / 地面色ブレンド(地形層 albedo を根元に混ぜる。エコトープ色の第 1 版)。
- 局所力: `PhysicsCharacter` の速度を風テクスチャへ書く(M4 の局所力の供給元)。
- 検証: 実機の低木通り抜け・草地の目視。

## 3. 後回し(意図的に含めない)

- **アセンブリ(葉部品の階層インスタンス化)**: 樹種のバリエーションで VRAM が効き始めたら。meshlet にインスタンス階層を 1 段足す形。
- **ボクセル遠景**: 作らない(インポスタで足りる想定。足りなければ再検討)。
- VRS、async compute での植生シェーディング、遠景ハイトフィールド影、主人公専用カスケード(`HorizonZeroDawn_GraphicsGap.md` §3-3)、汎用 PCG グラフ、変形雪。

## 4. 罠(先回り)

- `meshopt_SimplifyPrune` は非連結の小成分を消す。植生は必ず `aggregateGeometry` で外す(M0 で確認)。
- `MeshletInstanceGpu`(128B)と `StaticMeshMeshlet`(32B)は凍結。per-instance / per-mesh の追加は並列配列 or メッシュヘッダの新セクションで。
- Masked は SW ラスタ不可・メッシュレット影不可。M5 で影は解決するが、SW ラスタは解決しない(小三角形の Masked 葉カードは HW ラスタに残る)。→ 木の近景は不透明にする理由。
- WPO を持つメッシュは cull 球を膨らませないと風で端が消える。`maxPositionOffset` を cook 設定に。
- golden fixture(両言語)は `MaterialProduct` のフィールド追加で必ず更新。
- グラフマテリアルの変更(TwoSided/Foliage モデル/VertexContext 拡張)は既存マテリアルの**再 cook**を要求する(SourceHash が変わる)。
- インポスタ焼きは cook に GPU を要求する。CI / CLI cook の前提を文書化してから M6 に入る。
- 密度マップの決定性は「タイル座標 × 種 × 格子 index」のハッシュだけに依存させる。カメラ・フレーム・スレッド順を混ぜない。
