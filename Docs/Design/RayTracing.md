# レイトレースのシーン表現(BLAS / TLAS)

インライン RayQuery(DXR Tier 1.1)だけを使う。RT パイプライン・シェーダテーブルは持たない。
使うパス: PathTracer / ProbeBake(GI プローブの焼き)/ DebugView の RT 検証ビュー。

## 1. 持ち主と寿命

| もの | 持ち主 | 寿命 |
|---|---|---|
| 静的メッシュの BLAS | `RenderMeshSystem`(全シーン共有。`BlasEntry`) | メッシュ GPU 実体と一体。参照が途絶えたら tick 猶予後に破棄 |
| スキンメッシュの BLAS | `SkinningFeature`(スキンインスタンスごと。`SkinnedInstance::rayTracingBlas`) | スキンインスタンスと一体。LOD 切替で作り直し |
| TLAS + ヒットシェーディングテーブル | `RayTracingScene`(シーンごと) | TLAS は毎フレーム作り直し、テーブルはフレームトランジェント |

`RayTracingScene::Update(graph, meshes, skinning)` が毎フレーム(`RayTracingNode::PrepareScene`、RT 対応 GPU のみ)
インスタンスを集め、1 つのパス `RayTracingSceneBuild` に BLAS のビルド / refit / 詰め直しと TLAS のビルドを積む。
スキニングのパス(`CollectNode::PrepareScene`)はこれより前に積まれる(RenderGraph は宣言順に実行する)。

## 2. アルファテスト(Masked マテリアル)

- BLAS のジオメトリはすべて**非不透明**で作る。BLAS はメッシュ単位で共有するが、マスクかどうかはインスタンスのマテリアルで決まるため。
- アルファテストするサブメッシュ(Masked で、マスクとしきい値の所在が分かっている = §2.1)を**含まない**インスタンスには TLAS の
  `ForceOpaque` を付ける(ハードウェアで確定 = 候補を返さない)。
- それ以外のインスタンスの三角形は候補としてシェーダへ返る。シェーディングテーブルの `materialFlags` bit1(`kShadeFlagAlphaTested`)が
  立ったエントリだけ、§2.1 の所在から読んだマスクの値 >= しきい値で採否を決め、それ以外の候補はそのまま確定する。
- トレースは正典モジュール `ZnShaders/Scene/RayTracing.slang` の `RtTraceClosest` / `RtTraceOcclusion` で行う(候補ループを各パスに書かない)。
  ヒットのベースカラーは `RtEvaluateBaseColor`。レイからのテクスチャ読みは `RtSampleTexture`(常駐下限 mip でクランプ。
  ストリーミング中の未マップ mip は 0 になるため)。

### 2.1 RT サーフェス記述(2026-10-03 実装)

生成 PS はレイから実行できないので、**cook がベースカラー式とマスク式の「形」を解析し、パラメータブロック内の所在を product に記録する。
RT シェーダはその所在から実行時にパラメータブロックを読む**(値をコピーしない = インスタンスの override・Dynamic Material Instance・
ストリーミングの既定テクスチャの差し替えがそのまま効く)。決まった形だけを受け、形に合わなければ cook で警告して RT では安全側
(色 = 灰、マスク = 不透明)に倒す(黙って別のテクスチャを使わない)。旧実装の「テクスチャ表の先頭 = アルベド近似」と
「しきい値の CPU コピー(unorm16)」は廃止した。旧実装では glTF AlphaBlendModeTest の大理石が RT で橙色になっていた
(テクスチャ表の先頭がベースカラーでなかったため)。置き換え後は RtAlbedo で大理石の色になり、カットオフ 0.25 / 既定 / 0.75 の
マスクもラスタと一致することを確認した(2026-10-03、一時シナリオで目視)。

1. **受ける形**(`ZenEditor.Material/Compiler/RtSurfaceAnalysis.cs`。`SlangMaterialCompiler` が lower した BaseColor / OpacityMask を渡す):
   値 = **テクスチャ(高々 1 つ)× 動的係数(高々 1 つ)× 定数倍率(いくつでも畳む)** の積だけを受ける。
   - 乗算(`BinaryExpr Multiply`)は入れ子も含めて項へ平坦化し、項を分類する: テクスチャ項 = `Tex(uv).c`(マスク: 1 成分の `SwizzleExpr`)/
     `Tex(uv).rgb`(ベースカラー)で、UV は `TexCoordExpr` 素通し(UV0 か UV1)。動的係数項 = `ParamExpr`(スカラ、ベクトルの
     1 成分 / `.rgb` スウィズル、ベースカラーではベクトルパラメータそのもの)。定数項 = `ConstantExpr` / `float3|float4(定数…)`。
     スカラ項のベクトルへのブロードキャスト(`ConvertExpr`)は素通し。
   - テクスチャ項 2 つ以上・動的係数 2 つ以上・それ以外の項(頂点カラー、UV の変換、lerp、加算、カスタム式 …)・テクスチャ表の
     255 番目以降は「受けない」(cook の警告: `MaterialBake.RtSourceWarnings`)。
2. **product**: `MaterialProduct::rtSources`(`ProductSpan<MaterialProductRtSource>`、`kMaterialRtSourceCount` = 3 件。
   [0] ベースカラー / [1] マスク / [2] しきい値)。レイアウト変更 = 全マテリアル自動再 cook。各要素は
   `status`(0 = 受けない / 1 = 受けた)、`textureIndex`(テクスチャ表の index。0xFF = 無し)・`textureChannel`(マスクの成分。
   ベースカラーは rgb 固定)・`uvSet`、`factorParameterId`(パラメータ表の Guid)・`factorComponent`(ベクトル内の先頭成分 0..3)・
   `factorComponentCount`(0 = 係数無し / 1 = スカラ。ベースカラーでは rgb へブロードキャスト / 3 = rgb)、`constantScale`(float3。マスクは x)。
   しきい値は Masked のときだけ status 1 で、well-known パラメータ OpacityMaskClipValue を係数として指す(コピーを持たない)。
3. **ランタイム**: `ResMaterial::LoadProduct` が「テクスチャ参照欄のブロック内オフセット」「係数のブロック内オフセット(+4 × 成分)」へ解決し
   (`MaterialRtSource`。表に無いパラメータ・成分の範囲外・件数違いは破損としてロード失敗)、動的インスタンスは親の所在をそのまま持つ。
   `MaterialBindingCache` が `MeshMaterialBinding::rtBaseColor / rtOpacity / rtClipValue` へ写す。所在ごとの形も検証する
   (しきい値 = テクスチャ無し・スカラ係数 1 成分が必須、マスク = 係数 0/1 成分)。
   - 今回より前の cooked(product の版・root サイズが違う)は `ProductView::Open` で弾かれ、マテリアルのロード自体が失敗する
     (product の版の変更 = 自動再 cook の対象)。RT の縮退には進まない。
   - 現形式で `rtSources` が空、または status 0 の所在は無効 = RT では灰(ベースカラー)・不透明(マスク)。
4. **シェーディングテーブル**(`RayTracingScene::ShadeEntry` 80B = `RtShadeEntry`。+64 以降は焼いた面の SRV = RtSurfaceBake.md §3.6): `materialParamOffset` 基準の所在
   (`clipValueRef` / `opacityTextureRef` / `opacityFactorRef` / `opacityConstant` / `baseColorTextureRef` / `baseColorFactorRef` /
   `baseColorConstant`)と `materialFlags`(既定レイアウト・アルファテスト・ベースカラー有効・係数 rgb・UV1・マスクの成分)。
   既定マテリアル(`GpuMaterial`)は同じ記述へ合成する(係数 = +0 の rgb、テクスチャ = +24)。
   PathTracer / ProbeBake / DebugView のテーブル読みはすべて `LoadRtShadeEntry` 経由。
5. **シェーダ**: 値 = テクスチャ項 ×(係数があればブロックの係数)× 定数。テクスチャ項は、ブロックの参照欄を読み、
   **まず `0xFFFFFFFF`(テクスチャ無し)なら 1** とし、それ以外だけ下位 24bit(上位 8bit は動的サンプラ)を SRV として `RtSampleTexture`。
   サンプラはパスの静的 LinearWrap(マテリアルのアドレス・フィルタ override は見ない = 近似)。UV1 は所在が求めるときだけ読む。
   ブロックは共有マテリアルパラメータバッファ(`RtShadeTable::materialParamsSrv`)。各パスは setup で `DeclareMaterialBufferRead` して
   その戻り値を渡す(PathTracer / ProbeBake(`AddVolumePass` の `materials`)/ DebugView の RT モード)。無効なら灰・不透明。

## 3. スキンメッシュ(refit)

- `SkinningFeature::AcquireRayTracingBlas` が、初めて求められたときに更新可能(`BlasDesc::allowUpdate`)な BLAS を作る。
  初回は `BuildBlas`、以後は毎フレーム `UpdateBlas`(refit)。トポロジ・頂点数は不変なので作り直さない(LOD 切替だけ作り直す)。
- スキン済み頂点は ping-pong(2 本を毎フレーム入れ替え)なので、ビルド / refit に今フレームの頂点(cur)を `BlasVertexSource` で渡す。
- スキン済み頂点の量子化窓(bias / step)はフレームごとに変わる。BLAS は snorm の生値のまま持ち、cur の窓の逆量子化を TLAS の
  インスタンス変換へ合成する(静的メッシュと同じ形)。
- `MeshInstance::skinning`(`SetSkinnedFrameState` で供給)が無効なスキン済み頂点は TLAS に載せない(凍った姿勢の嘘の影・GI を出さない)。
- refit を続けると BVH の質は落ちる。定期的な作り直しは未実装(必要になったら LOD 切替と同じ経路で作り直す)。

## 4. コンパクション(静的メッシュ)

- 静的メッシュの BLAS は `BlasDesc::allowCompaction` で作る。ビルドが圧縮後のサイズを readback へ書き、
  `Device::GetBlasCompactedSize` が非 0 になった(= GPU がビルドを終えた)フレームで `Device::CreateCompactedBlas` で必要量の BLAS を作り、
  同じパスで `CopyBlasCompacted` してから TLAS はそちらを指す。
- 詰め直す前の BLAS は、コピーを記録したフレームが終わってから `RenderMeshSystem::BeginBlasUpdate` が破棄する(scratch の解放と同じ作法)。
- スキンメッシュの BLAS は詰め直さない(更新する BLAS は詰め直すと更新できなくなるため。`allowUpdate` と `allowCompaction` は併用不可)。

## 5. RHI の契約(`ZnRhi/RhiTypes.h`)

- `TlasInstance::flags`(`TlasInstanceFlags`): `ForceOpaque` / `ForceNonOpaque` / `TriangleCullDisable` / `TriangleFrontCounterClockwise`。
- `BlasDesc::allowUpdate` + `CommandContext::UpdateBlas(handle, vertexSources)`。
- `BlasDesc::allowCompaction` + `Device::GetBlasCompactedSize` / `Device::CreateCompactedBlas` / `CommandContext::CopyBlasCompacted`。
- 同期: 頂点の書き込み(コピー / スキニングの UAV)→ ビルドは `→ AccelStructBuild`、ビルド / refit / コピー同士は
  `AccelStructBuild → AccelStructBuild`(加速構造のコピーも同じ段)、TLAS → 参照は `AccelStructBuild → AccelStructRead`。

## 6. 検証

- RhiTests: `GoldenRayTracingTest`(インスタンスのフラグ・refit・コンパクションを含む。`Docs/Design/RhiGoldenTests.md`)。
- RendererTests: `RayTracingRenderTest`(RT 検証ビューで、マスクのアルファテスト・スキンの refit・コンパクションを実 GPU で確かめる)、
  `RayTracingSceneTest`(BLAS キャッシュの寿命)。アルファテストは §2.1 の所在の形で: しきい値・係数・定数倍率、参照の上位 8bit(動的サンプラ)、
  テクスチャ欄 = 無効値(係数だけ)、所在の無い Masked = 不透明、結線を変えずにブロックを書き換えると次のフレームから効く。
  ベースカラーは RtAlbedo の画素で: テクスチャ × rgb / スカラ係数 × 定数、所在無し = 灰、既定マテリアルの合成、UV0 / UV1 の選択。
- C#: `RtSurfaceAnalysisTests`(受ける形 / 受けない形、テクスチャ表の先頭がベースカラーでない場合の index、glTF インポータの MASK の形)、
  `MaterialProductGoldenTests`(言語境界の blob。C++ 側は `MaterialProductBlobTest`)。
- EngineTests: `DynamicMaterialInstanceTest.RtSourcesResolveToBlockOffsets` / `RtSourceWithUnknownParameterFailsLoad` / `RtClipValueWithoutFactorFailsLoad`(所在の解決と破損検出)。
- RenderIntegrationTests: `DynamicMaterialTextureWait`(焼き直した欄を RT のベースカラーの所在が指す)。

## 7. 未対応・既知の差

- §2.1 の形に合わないベースカラー / マスク(頂点カラー・UV の変換・lerp・加算・テクスチャ 2 枚 …)は、マテリアルのヒット面の焼き
  (`Docs/Design/RtSurfaceBake.md`。2026-10-09)が焼き上がるまでの間だけ灰・不透明。焼いた後はマテリアルの式を UV 空間で評価した値。
- RT はマテリアルのサンプラ override(アドレス・フィルタ)を見ない(静的 LinearWrap)。
- 半透明(Translucent/Additive)のサブメッシュはレイが素通りする(`materialFlags` bit12 `kShadeFlagTranslucent`。候補として返して
  確定しない。含むインスタンスは ForceOpaque を外す)。ラスタで影を落とさず G-Buffer に載らないのと揃える(2026-10-09。それまでは
  不透明の灰色の板として当たり、窓のガラスが GI の光を遮っていた = UeSceneComparison_Findings F-022)。屈折・色付きの透過は未対応。
- 両面マテリアル(`MeshMaterialBinding::twoSided`)はヒット表の `materialFlags` bit7(`kShadeFlagTwoSided`)に載る。
  「ジオメトリの内側」の判定は `RtHitIsInsideGeometry`(片面の裏面だけ)で、GI プローブのベイク・更新はこれで validity の減点・
  距離の短縮・位置補正の押し出しを決める(2026-10-08。巻き順だけで判定していた頃は、カーテンの裏のプローブが真っ黒な「壁の中」になり
  受光面に黒い楕円が出た)。パストレーサ・DebugView は未対応(裏面の扱いは従来のまま)。

- 地形ノード・海のクリップマップ(頂点差し替えのインスタンス)は TLAS から除外(per-node BLAS は未実装)。
- プロシージャル AABB の BLAS、加速構造の GPU アドレス、外部スクラッチは持たない。
