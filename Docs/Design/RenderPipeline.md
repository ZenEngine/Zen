# RenderPipeline 設計(Recipe → compile → 実行計画 / 型付き成果 / 分岐)

作成: 2026-09-05。状態: **実装済**(Renderer/Entry/RendererTests/RenderIntegrationTests ビルド通過。GPU テストは末尾)。
第 2 レビュー(同日)対応済: 能力(Capability)による Output 差し替え、分岐別の検証、Declare の実行時強制、成果の固定 slot、
PrepareScene のエンジンフレーム境界、NodeRequest(instanceId/params)、検証ポリシー(Fail / LastKnownGood)、登録簿世代と Rebuild。
第 3 レビュー(2026-09-06)対応済: 能力は成果を読まない(引数渡し)、PrepareScene は分岐非依存・view 無し文脈(RenderScenePrepareContext)、
scene 共有 feature へは device フレーム番号、成果の生成相(ViewPrepare/GraphBuild)の compile/実行時検査、実行状態(RenderPipelineExecution =
ViewportHistory 所有)の分離で計画は不変・並列構築可、同一位相キーの Modifies 曖昧順序をエラー、sealed ノード(登録簿が差し替え拒否)、
**静的 Describe → compile → 通った構成だけ実体化**、transactional な AddNode/Rebuild(失敗時は既存の計画/実体が無傷)。
第 4 レビュー(2026-09-06)対応済: PrepareView にも Requires<T>(ViewPrepare) の実行時ゲート、RebuildStalePipelines は失敗を成功に数えず
標準 Recipe へフォールバック(それも失敗なら failed = unload 不可を報告)、位相の並びは (phase, priority) の tuple 比較(位相跨ぎ無し)、
スレッド契約を「1 実体 = 直列、並列は viewport ごとの別実体」に明文化、露出解決は per-call 値(ノードのパス設定を書かない)。
FSR/XeSS の土台(2026-09-06): **内部解像度と出力解像度の分離**(§5)と **RHI のネイティブ資源公開**(§6)。
XeSS プラグイン(2026-09-06): **Taa を独立ノード化**(差し替え単位)、**ジッタ系列の能力化**(ITemporalJitterProvider)、
**AaMode External**、**Recipe カスタマイザ**(プラグインが標準 Recipe へ介入)、**XessUpscaler モジュール**(§7)。
据え置き: Recipe の型付き versioned schema と登録簿の GUID/ABI version(アセット化・バイナリプラグイン配布の直前に入れる)。
動機: 旧 `RenderPipeline.cpp`(3702 行)は `Render()` に 14 段の `Add*Passes` が固定順で手書きされ、feature は
型付き getter で直接引き、全パスのオブジェクトを 1 クラスが所有していた(「閉じた登録簿」)。第 1 段で
「core + 登録制ステージ(SortKey 順)」へ分解したが、レビューで次が残った:
(1) PrepareFrame が分岐を無視して全ステージで走る (2) FindPass の null 契約と参照外しの矛盾
(3) 名前ハッシュ+static_cast の型不安全 (4) completed 打ち切りで AfterOutput が実行されない
(5) 可変フィールド群+Blackboard の二重管理 (6) 登録簿が「作れる」と「使う」を混同 (7) enableSsr が SSS を道連れ。
本設計はこれらを、**依存を宣言して compile で検証し、確定した実行計画で回す**形に格上げしたもの。

---

## 1. 原則(UE / URP / O3DE の良い部分の組み合わせ)

```
RenderPipelineNodeRegistry   … 作れるノード(語彙。O3DE の Pass Template 登録)
        │
RenderPipelineRecipe         … 使うノード(構成。Add/Disable/Replace/InsertAfter。O3DE の Pass Request 列)
        │  compile・validate
RenderPipelinePlan           … 不変の実行計画(依存順・分岐別の列・検証エラー)
        │
RenderFrame        … 型付き成果ストア(Read/TryRead/Write。URP の ContextContainer / UE RDG の Blackboard)
        │                       + 能力(Capability<C>: ノードの振る舞いの契約。IPickingServices / ITemporalJitterProvider)
RenderGraph                  … GPU リソース依存(既存)
```

1. **core は型に依らない**: `RenderPipeline` = Recipe → 登録簿の**静的宣言**(`static Describe`)で compile → 通った構成だけ
   factory で実体化(PSO 等の GPU 資源は検証後にしか確保されない)→ 分岐選択、PrepareScene/PrepareView/BuildGraph の駆動、
   `FindNode<T>` / `Capability<C>`。AddNode/Rebuild は **transactional**(新しい構成が検証を通ったときだけ差し替え。失敗なら
   既存の計画と実体はそのまま。AddNode は null を返す・Rebuild は false)。
2. **順序の真実は依存宣言**: 各ノードは `Declare()` で `Phase`(既定優先度)と
   `Requires<T>/Optional<T>/Produces<T>/Modifies<T>/ModifiesIfPresent<T>`、`ProvidesCapability<C>/RequiresCapability<C>`、
   `After(id)/Before(id)`、分岐を宣言する。compile は **分岐ごと**に producer の存在(ノードが走る各分岐に producer が要る)・
   重複(同分岐)、能力の存在・重複、instanceId 重複、成果の型指紋(同名の別型)、循環(分岐ごと)、位相逆走を検証する。
   依存辺は同じ分岐を走るノード間にだけ張る。違反ノードを外すと依存先が消えるので**収束まで再検証**する。
   実行時は Requires/**Modifies** の成果が揃わないノードを飛ばす(フォールバック)。ModifiesIfPresent は順序だけ拘束し不在でも走る
   (Velocity を書き足す Water/PostProcess、MeshletShadowContext を埋める Shadow)。
3. **成果は型付き・固定 slot**: `ctx.Write<SceneColorProduct>(h)` / `ctx.Read<GBufferProduct>()` / `ctx.TryRead<SsrProduct>()`。
   compile が全ノードの宣言から `RenderPipelineProductLayout`(名前 → offset/size/align)を作り、ストアは整列済み arena に
   1 回だけ bind する(フレームごとの確保・`vector<byte>` への reinterpret_cast は無い)。型は名前 + サイズ + 整列の指紋で照合。
   **宣言は実行時に強制される**: core が各ノードの呼び出し前にその宣言と実行中の相をストアへ渡し、Requires/Modifies に無い成果の Read、
   Optional の Read、Produces/Modifies/ModifiesIfPresent に無い Write、相の逆行を違反として 1 回ログ + 計数する
   (`RenderPipeline::DeclarationViolations()`。FullPipelineStability / RenderPipelineBranch が 0 を確認)。
   **成果には生成相がある**: `Produces<T>(RenderProductPhase::ViewPrepare)` は PrepareView で書く成果(SunTransmittance/FogVolume)、
   既定の GraphBuild は BuildGraph で書く成果。読む側は `Requires<T>(readPhase)` で読む相を宣言し、compile が readPhase >= 生成相 を
   検査する(BuildGraph 生成の成果を PrepareView で読む構成は compile エラー)。scene 単位の準備は成果を持たない。
   **実行状態は計画から分離**: 成果ストアと診断(skipWarned/violations)は `RenderPipelineExecution`(ViewportHistory 所有)にあり、
   `RenderPipelinePlan` は不変・共有可能。
   **スレッド契約**: 1 つの RenderPipeline 実体は Render 呼び出し単位で単一スレッド(ノードはパス実体と永続リソースを所有し、
   view 依存の可変状態を持ち得る)。並列に描くときは viewport ごとに別実体(RenderSystem::GetOrCreateViewportPipeline。PSO は
   PsoCache 共有)。同一実体で複数 view を並列構築する契約は**持たない**(VR 左右眼で要るなら、ノードの view 依存状態を
   ViewportHistory へ移す監査を済ませてから広げる)。露出のような view 依存の値は成果(ExposureProduct)として Render ごとに
   解決し、パス設定(TonemapParams 等)には書かない = その第一歩。
   **実行時ゲートは両相**: Requires/Modifies の成果が無いノードは BuildGraph を飛ばす。PrepareView では `Requires<T>(ViewPrepare)`
   と宣言した成果だけがゲート対象(BuildGraph 生成の成果は無くて当然)。
   誰が書くかは Declare が唯一の真実。SceneColor の現在値はここだけ(Blackboard の二重書きは廃止)。
   パス私有型の成果(シャドウ行列群・メッシュレット出力)は Renderer 内部の InternalProducts.h。
4'. **振る舞いは能力(Capability)で引く**: 成果はデータ、能力はサービス(`RenderPipelineCapabilities.h`)。Picking は
   `IPickingServices`、TAA/アップスケーラは `ITemporalJitterProvider` を `ProvidesCapability<C>()` + `QueryCapability()` で提供し、
   Wireframe/Collect は `RequiresCapability<C>()` + `ctx.pipeline.Capability<C>()` で引く(具象ノード型への FindNode 依存は無い)。
   能力はパイプライン単位の singleton(分岐を跨いで使う。provider 重複はエラー、Requires したノードでは non-null 保証)。
   **能力の実装は成果ストアを読まない**(必要な値は引数で受ける: AddWireframePickPasses(ctx, picking))。成果アクセスの監査は
   呼び出し元ノードの宣言で行われるため。
   **能力にするのは振る舞いだけ**(2026-09-22 に旧 `IOutputServices` を廃止): 露出の解決は成果 `ExposureProduct`(Exposure ノードが
   Main/DebugView 両分岐で作る)、置き換え表示へのオーバーレイ合成は AfterOutput の `EditorHud`(全分岐)、選択アウトライン/アイコンの
   有無は `RenderPipelineDesc.editorOverlays`(Collect が読む)へ分解した。「Output が持っているから他が借りに来る」構造は無い。
   → Recipe で `Replace(u8"Tonemap", u8"Game.FilmTonemap")` しても、FinalColor を Produces すれば置き換え表示/オーバーレイはそのまま動く。
   標準ノード同士の内部結合(GBuffer の Hzb/MeshletCull、Shadow の MeshletShadow 等)は **sealed** なノードにだけ許す
   (`FindNode<T>()`・null 可)。sealed = GBuffer/Shadow/Sky/Picking/Ssr/RayTracing/Lighting/Subsurface/PathTracer/Velocity。
   登録簿は sealed な id の Register/Unregister を拒否する(エラーログ)。差し替え可能にしたいものは能力へ昇格させてから sealed を外す。
4. **分岐は事前に選ぶ**: core が view の表示モードから `RenderBranch`(Main / Wireframe / DebugView)を 1 つ選び、
   その分岐に宣言されたノードだけ Prepare も BuildGraph も回す。AfterOutput のノードは既定で全分岐(共通 finalizer)。
   `completed` による打ち切りは無い。
5. **Prepare は 3 相**: `PrepareScene`(scene につき**エンジンフレーム** 1 回 = `RenderScene::TryBeginFramePrepare(device.FrameCount())`。
   **分岐に依らず全ノード**を view の無い文脈 `RenderScenePrepareContext{pipeline, graph, scene, frameIndex}` で回す = どの表示モードの
   viewport が先に描いても準備は同じ。scene 共有 feature の「同一 frameIndex の再呼び出しは no-op」契約には device のフレーム番号を渡す。
   `RenderPipeline::PrepareScene(graph, scene)` として単独でも呼べる)/ `PrepareView`(view ごと・活性分岐のみ。カメラ依存の地形 LOD は
   ここ。ctx.frameIndex = device フレーム)/ `BuildGraph`(依存順)。
6. **1 ノード = 1 クラス = 1 ファイル**(`Private/Pipeline/Nodes/*`)。ノードは自分のパス群/PSO/永続リソースを所有し、
   他ノードのオブジェクトが要るときだけ `ctx.pipeline.FindNode<T>()`(null 可・名前文字列も照合)。
7. **命名**: PipelineNode(構成上の単位・オーケストレータ)/ Renderer(状態を持つ再利用描画実装。CascadedShadowRenderer 等)/
   RenderGraph Pass・AddXxxPass(実際の GPU 処理)。
7'. **既定の並びは (phase, priority) の tuple 比較**: priority は位相内の相対順で、値が大きくても次の位相へ食い込まない
   (旧 phase+offset は priority >= 100 で位相を跨いだため廃止)。同一 (phase, priority) の並びは Recipe 順。
8. **Recipe は NodeRequest 列**: `{instanceId, typeId, params}`。同じ型を 2 回積むときは instanceId を分ける
   (`Add(u8"Game.Blur", u8"Blur.Near")`)。FindNode<T> は実行順で最初、FindNode(instanceId) は個別。AddNode したノードも
   Recipe に要求として追記される(`Recipe()` が常に現在の構成)。同じ成果を差し替える(Modifies)ノード同士が**同じ位相キー**で
   After/Before の到達関係を持たないときは曖昧として compile エラー(順序を明示する。位相キーが違えば宣言された順)。
   **差し替え(Modifies / ModifiesIfPresent)→ 読み手(Requires / Optional)も辺**(2026-11-05): 位相キーが前の modifier から
   その成果の読み手へ順序辺を張る(優先度の並びだけに任せない。Before で逆転させると循環エラー)。読み手が modifier と
   **同じ位相キー**で到達関係を持たないときも曖昧として compile エラー(差し替え前後のどちらを読むか決まらない。後着を外す)。
   差し替え前を読みたいなら位相キーを modifier より前に置く。
9. **失敗モード**: `RenderPipelineDesc::validationPolicy`。`Fail`(既定・開発時)= 全件ログ + `ZEN_EXPECTS` で落とす。
   `LastKnownGood` = 直前に検証を通った計画を使い続ける(無ければ違反ノードを外した計画)。アサート無効ビルドでは Fail も
   自動的に LastKnownGood と同じ挙動。直近の compile のエラーは `LastCompileErrors()`。
10. **登録簿の世代**: `RegisterDefaultRenderPipelineNodes()` は**未登録の id だけ**登録する(RenderSystem 生成時と
   RenderPipeline 生成時。プラグインが同じ id "Tonemap" を差し替えていても標準実装で上書きしない)。Register/Unregister で
   `Generation()` が進み、`RenderSystem::RebuildStalePipelines()` が古い世代のパイプラインを Recipe から作り直す
   (プラグイン unload 前に呼ぶ。AddNode で足した所有ノードは登録簿に無いので失われる=警告)。返値 `RebuildReport{rebuilt, fellBack,
   failed}`: Recipe が通らなければ標準 Recipe へフォールバック(`RebuildWithRecipe`。古いプラグインコードへの参照を必ず断つ)、
   それも通らなければ failed(`SafeToUnload()==false` の間は unload してはいけない)。

## 2. 構造

```
Public/ZnRenderer/Pipeline/
  RenderPhase.h              … 位相(既定優先度)+ RenderBranch/RenderBranchMask(Overlaps/Includes/RenderBranchName)
  RenderPipelineDeclaration.h… ノード宣言(RenderPipelineNodeDeclaration)+ 成果の型指紋 + アクセス種別(Allows)
  IRenderPipelineNode.h      … ノード契約(Declare/PrepareScene/PrepareView/BuildGraph/QueryCapability)、宣言ビルダ、BuildContext
                               (request 付き)、RenderPipelineNodeRegistry(id → factory・Generation)、ZEN_RENDER_PIPELINE_NODE
  RenderPipelineCapabilities.h … 能力の契約(IPickingServices / ITemporalJitterProvider)
  RenderPipelineProducts.h   … RenderPipelineProductLayout(= RenderCore TypedSlotLayout + 生成相)/ RenderPipelineBlackboard
                               (= RenderCore TypedSlotStore を内包 + 宣言との突き合わせ)と公開の成果タグ。器(配置・型指紋・存在)は
                               ZnRenderCore/TypedSlotStore.h = Unity の ContextContainer が core パッケージにあるのと同じ層分け(2026-09-22)
                               (DrawLists/SunTransmittance/GBuffer/Ssao/Ssr/LightInputs/SceneColor/SceneDepth/SssDiffuse/PathTracerState/
                               SkyLuts/FogVolume/Velocity/ThinLayer/SeparateTranslucency/UpscaledColor/Exposure/FinalColor)
  RenderFrame.h    … RenderScenePrepareContext(scene 準備。view 無し)/ RenderFrame(固定文脈 + frameIndex + 成果ストア参照)
  RenderPipelineExecution.h  … 実行状態(成果ストア・skipWarned・violations。ViewportHistory 所有)
  RenderPipelineRecipe.h     … NodeRequest / Recipe と DefaultRenderPipelineRecipe(settings)
  RenderPipelinePlan.h       … 候補(RenderPipelineNodeCandidate = 静的 describe/factory or 既存実体)→ compile 済み計画(不変。
                               分岐列・能力 provider 表・成果配置(相付き)・errors)。Bind で実体を結び付ける
  RenderPipelineDesc.h       … view 種別の設定 + validationPolicy(ノードが読む。機能 bool は増やさない)
  SceneTextures.h            … GBufferOutput と G-Buffer フォーマット(公開契約)
Public/ZnRenderer/RenderPipeline.h … core(PrepareScene/Render/Capability<C>/FindNode/Plan/AddNode(transactional)/Rebuild(transactional)/DeclarationViolations)
Private/Pipeline/
  RenderPipelinePlan.cpp     … compile/validate(分岐別・収束)/実行順/分岐列/配置
  RenderPipelineProducts.cpp … 配置とストアの実装(arena・宣言違反の検出)
  InternalProducts.h         … 内部成果タグ(MeshletShadowContext/ShadowMaps/MeshletCull/ProbeBake/CloudShadow/ClusterGrid)
  PipelineCommon.h/.cpp      … 共有 CVar・純関数ヘルパ・OptionalProduct<T>
  RenderPipelineRecipe.cpp   … Recipe/登録簿/既定 Recipe
  Nodes/DefaultRenderPipelineNodes.cpp … 標準 24 ノードの登録
  Nodes/<Node>.h/.cpp        … 各ノード、SkyAtmosphereRenderer
```

### 2-1. 標準ノード(既定 Recipe 順 = 位相順)

| 位相+優先度 | ノード | Requires | Produces / Modifies | 分岐 |
|---:|---|---|---|---|
| 0 | Collect | (能力: Picking は任意。選択/アイコン収集の有無は Desc.editorOverlays) | DrawLists, SunTransmittance(**ViewPrepare**・地形 LOD もここ), MeshletShadowContext。PrepareScene = マテリアル flush + スキニング | All |
| 10 | Wireframe | DrawLists | FinalColor | Wireframe |
| 100 | GBuffer | DrawLists | GBuffer, MeshletCull | Main+Debug |
| 200+0 | Shadow | DrawLists, GBuffer(深度だけ読む) | ShadowMaps / modifiesIfPresent MeshletShadowContext(**G-Buffer 直後** = VisBuffer リゾルブの async と重なる位置。2026-09-28) | |
| 200+10 | Decal | GBuffer | modifies GBuffer | |
| 310 | CloudShadow | — | CloudShadow | |
| 400 | Environment | GBuffer, ShadowMaps, SunTransmittance, After(Shadow) | (SkyLight/プローブ焼き。ベイク状態は前フレームのオブジェクト参照) | |
| 200+50 | Ssao | GBuffer(Decal の後) | Ssao(2026-09-22 は Shadow の前 = r.SSAO.Async でシャドウと重ねる位置だったが、2026-09-28 に Shadow が G-Buffer 直後へ移り、重なる相手は Environment 以降になった。r.SSAO.Async は既定 Off) | |
| 200+20 | Velocity | DrawLists, GBuffer(Decal の後), MeshletCull | Velocity(2026-11-05 に BeforeTransparents から移動。G-Buffer の深度に depth EQUAL。生成条件 = TAA/外部 AA・水・モーションブラー・SSR/反射・Velocity 表示のいずれか。PT が置き換えるフレームは作らない) | |
| 510 | Ssr | GBuffer (+Velocity) | Ssr(Velocity があれば反射面の履歴と交点の前フレーム色を動体の速度で再投影。無い画素 = カメラ再投影) | |
| 520 | Picking | DrawLists, GBuffer, MeshletCull | 能力 PickingServices | |
| 530 | LightInputs | After(Environment) | LightInputs | |
| 540 | RayTracing | LightInputs | ProbeBake | |
| 550 | Lighting | GBuffer, ShadowMaps, LightInputs, SunTransmittance, ProbeBake (+Ssao, Ssr, CloudShadow) | SceneColor, SceneDepth, SssDiffuse, ClusterGrid | |
| 600 | Subsurface | SceneColor, SceneDepth, GBuffer (+SssDiffuse) | modifies SceneColor | |
| 610 | PathTracer | LightInputs, SceneColor | modifies SceneColor / PathTracerState | |
| 700 | Sky | SceneColor, SceneDepth, LightInputs | modifies SceneColor / SkyLuts | |
| 800 | VolumetricFog | SceneColor, SceneDepth, ShadowMaps, SunTransmittance, ClusterGrid, LightInputs (+CloudShadow, PathTracerState) | modifies SceneColor / FogVolume(**ViewPrepare**) | |
| 450+40 | HairShadow | LightInputs | HairShadowMaps(Lighting / Translucent / Effect / Hair が Optional で受ける。`StrandHair.md` §6.3) | Main |
| 900+5 | Hair | SceneColor, SceneDepth (+ShadowMaps, LightInputs, ClusterGrid, CloudShadow, SunTransmittance, ProbeBake, PathTracerState) | modifies SceneColor / modifiesIfPresent Velocity(SceneDepth へも書く。`StrandHair.md` §4.1) | Main |
| 910 | Water | DrawLists, SceneColor, SceneDepth, ShadowMaps, ClusterGrid, SunTransmittance, LightInputs (+FogVolume, CloudShadow, PathTracerState, SkyLuts, ProbeBake) | modifies SceneColor / modifiesIfPresent Velocity | |
| 920 | Translucent | DrawLists, SceneColor, SceneDepth (+照明資源) | modifies SceneColor / **SeparateTranslucency**(DOF 後に合成する半透明の層。TranslucentAfterDof リストがあるときだけ。`TranslucencyPass.md` §10) | |
| 1000 | DebugSpheres | SceneColor, SceneDepth, LightInputs, ProbeBake (+PathTracerState) | modifies SceneColor | |
| 1100 | Taa | SceneColor, SceneDepth, DrawLists, MeshletCull (+PathTracerState) | modifies SceneColor / modifiesIfPresent Velocity / 能力 TemporalJitterProvider | |
| 1100+10 | PostProcess | SceneColor, SceneDepth, DrawLists, MeshletCull (+Ssr, ThinLayer, PathTracerState, SeparateTranslucency) | modifies SceneColor / modifiesIfPresent Velocity / **PreBloomSceneColor**(Bloom 合成直前の HDR = 測光入力)。SeparateTranslucency があれば DOF / MB の後・Bloom の前に scene × a + rgb で重ねる | |
| 1200 | (XeSS.Upscaler: プラグイン) | SceneColor, SceneDepth, Velocity (+PathTracerState) | **UpscaledColor{color}**(出力解像度の HDR。SceneColor は触らない)/ 能力 TemporalJitterProvider | Main |
| 1200+50 | Exposure | SceneColor (+**PreBloomSceneColor** = あれば Bloom 合成前を測る。**内部解像度**) | Exposure(manualExposure / autoState。Auto なら自動露出パスを積む = 適応は 1 フレーム 1 回) | Main+Debug |
| 1200+100 | Upscale | SceneColor, SceneDepth (+UpscaledColor) | **OutputColor{color, depth}**(出力解像度。UpscaledColor があればその色、無くて内部≠出力ならバイリニア、深度はポイント。内部=出力ならハンドル素通し=**それでも必ず生成**) | Main |
| 1200+75 | LocalExposure | SceneColor (+PreBloomSceneColor = 測光と同じ Bloom 前の色), Exposure | LocalExposure(ピボット相対の log 輝度のグリッド。**無効なフレームは書かない**。SceneColor は書き換えない。LocalExposureImplementationPlan.md) | Main |
| 1200+200 | DebugView | GBuffer, SceneColor, SceneDepth, MeshletCull, LightInputs, Exposure (+Ssao …) | FinalColor | DebugView |
| 1300+10 | Tonemap | OutputColor, Exposure (+LocalExposure = 画素ごとの EV 補正を全体露出へ掛ける) | FinalColor(LDR・sRGB)/ **HdrOutputColor**(HDR 表示のときだけ。表示リニア 1.0 = 100 nits・RGBA16F。このとき FinalColor は (0,0,0,0) の透明な層 = HdrOutput.md §3) | Main |
| 1300+20 | Fxaa | — | modifies FinalColor / modifiesIfPresent HdrOutputColor(r.AA=2 のとき。HDR 表示では HdrOutputColor へ掛け、luma は紙白を 1.0 にした sRGB で測る) | Main |
| 1400 | SceneOverlay | OutputColor(深度), DrawLists | modifies FinalColor(グリッド / 開発アイコン / デバッグ描画 / 履歴検証 = **深度を読む**群。グリッド/アイコンは Desc.editorOverlays のときだけ持つ) | **Main のみ**(明示) |
| 1400+10 | EditorHud | DrawLists (+GBuffer, MeshletCull) | modifies FinalColor(選択アウトライン / メッシュ統計 / ギズモ / 軸ナビ = 深度を読まない HUD) | All(editorOverlays=false の Recipe は積まない) |

FinalColor は分岐ごとに別 producer(Wireframe / DebugView / Tonemap)。compile は分岐が重ならない限り重複 producer を許す。
SceneOverlay を Main に限定するのは、深度 SRV の Read が可視化モードの参照カウントカリング(表示に寄与しないパスの自動削除)を壊すため。
**解像度は成果名で契約する**: SceneColor / SceneDepth は常に内部解像度、OutputColor だけが出力解像度。出力解像度で動く段(Tonemap / Fxaa /
SceneOverlay)は OutputColor を Requires するので、Upscale を外すと producer 不在で compile が落ちる(位相順だけでは「順序」は保証できても
「意味」は保証できない — 2026-09-22 に一度その穴を作って直した)。
`DefaultRenderPipelineRecipe(settings)`: editorOverlays=false → Picking / EditorHud を外す、enableSsr=false → Ssr を外す(SSS は独立)、
enableLocalExposure=false → LocalExposure を外す(アセットプレビュー / サムネイル)。
末尾で登録簿の **Recipe カスタマイザ**(`RenderPipelineNodeRegistry::AddRecipeCustomizer`)を登録順に適用する = プラグインの介入点
(XeSS: r.XeSS 有効なら `Disable("Taa")` + `InsertBefore("Upscale", "XeSS.Upscaler")`)。判断材料(CVar)が変わったら
`NotifyRecipeInputsChanged()` で世代を進める → 標準 Recipe 由来のパイプラインは `RenderSystem::GetOrCreateViewportPipeline` の
次の取得時(WaitIdle 後)に `Rebuild()` が Recipe を再生成して作り直す(明示 Recipe のものはそのまま)。

### 2-1-b. 公開面(凍結する id と契約。2026-09-22)

10 年保守のために**外部(ゲーム側 Recipe / プラグイン)へ約束する id は少数に絞る**。それ以外の標準ノード id は内部扱い = 改名・統合・分割してよい
(O3DE は全パス名を公開して柔軟さを取り、UE はフックだけ公開して安定を取る。Zen は O3DE の機構で UE の姿勢を取る)。

| 公開 id | 操作 | 差し替え先が満たす契約 |
|---|---|---|
| `Tonemap` | Replace | `Requires<OutputColor, Exposure>` → `Produces<FinalColor>`(LDR・sRGB 符号化・出力解像度)。HDR 表示(`view.GetDisplayOutput()`)に対応するなら `Produces<HdrOutputColor>` も書き、FinalColor を透明な層にする(HdrOutput.md §3)。対応しない差し替えは SDR の不透明画像のまま = 表示側が紙白で載せる |
| `Upscale` | Replace / `InsertBefore` の anchor | `Requires<SceneColor, SceneDepth>` (+UpscaledColor) → `Produces<OutputColor{color, depth}>`(出力解像度。内部=出力でも生成) |
| `Taa` | Disable(+アップスケーラを InsertBefore("Upscale")) | ジッタ provider は `ProvidesCapability<ITemporalJitterProvider>`。アップスケーラは `Produces<UpscaledColor>`(SceneColor は触らない) |
| `Ssr` | Disable | 消費側は全て Optional |
| `Picking` | Disable | 能力 `IPickingServices` は任意(ゲーム view は無し) |
| `EditorHud` | Disable | `Modifies<FinalColor>` のみ(ゲーム view は無し) |

- 接続位置の語彙は **`RenderPhase`**(位相)。Recipe の `InsertBefore/After` は同じ位相キーのタイブレークにしか効かず、実行順の真実はノードの
  位相と依存宣言。anchor 不在の `Replace/InsertBefore/InsertAfter` は**検証エラー**(`RenderPipelineRecipe::Errors()` → compile の
  `LastCompileErrors()`。黙って先頭/末尾へ落とさない)。
- 「外したらどうなるか」の表は `RenderPipelineNodeTest.DisablingEachStandardNodeMatchesTheContractTable` が固定する(通るべきものは通り、
  壊れるべきものは producer 不在で落ちる)。内部 id を改名するときはこの表と公開 id 表を更新する。

### 2-1-c. 状態の寿命(所有者と無効化。2026-09-22)

| 種類 | 所有者 | 捨てる契機 |
|---|---|---|
| シーン単位(マテリアル/メッシュレット GPU シーン/feature の永続資源) | `RenderScene`(feature 群) | シーン破棄。view/パイプラインの再構築では動かない |
| ビュー単位の履歴(TAA/SSR/雲/霧/DOF/Hi-Z の HistoryTexture・露出適応・PP 基底/解決結果) | `ViewportHistory`(RenderSystem が ViewportId で所有。**パイプラインと別キー**) | `DestroyViewState` のみ。Recipe 再構築・登録簿の世代進行を跨いで**同じ実体**(テスト `ViewStateSurvivesPipelineRebuild`) |
| 前フレーム視点行列・履歴世代 epoch | `ViewportContext::ViewHistory`(Engine。GPU 資源を持たない) | `InvalidateTemporalHistory()`(カメラカット・シーン差し替え・リサイズ・サムネイルのジョブ切替)が**唯一の口** |
| フレームだけ(成果ストア・RenderGraph の transient) | `RenderPipelineExecution`(ViewportHistory 内)/ RenderGraph | 毎 Render で Clear |
| デバイス共有(PSO・シェーダバイトコード・サンプラ) | `PsoCache` / `ShaderLibrary` | RenderSystem 破棄 |
| **ノード所有の状態**(XeSS の SDK コンテキスト/履歴 等、プラグイン固有) | そのノード(= パイプライン所有。再構築で作り直される) | 上と同じ**無効化通知に従う**: `view.TemporalEpoch()` の変化 = InvalidateTemporalHistory を必ず見る(XeSS は view 切替/リサイズ/フレーム飛びに加えて epoch でもリセット。テスト XessUpscaler.PipelineUpscales… の frame 2) |

無効化の口は `TemporalHistoryKey{frameIndex, epoch}` 1 つ(RenderView::HistoryKey / TemporalEpoch)。履歴を持つノードを足すときは
HistoryTexture を使って key を渡すか、自前状態なら epoch 変化でリセットする。巨大な「ViewportHistory へ全部統合」はしない
(共通なのは識別と通知だけ。実体はそれぞれの所有者に置く)。

### 2-1-d. 診断(`renderpipeline.dump [viewportId]`。2026-09-22)

`RenderPipeline::DescribePlan(execution)` をログへ出す。将来の担当者が**コードを読まずに**答えられるようにするもの:
- 分岐ごとの実行順と**その理由**: 各ノードについて「この分岐で自分より前にいる、自分が読む/差し替える成果の最後の書き手」(例:
  `Upscale→OutputColor Exposure→Exposure`)と After。辺が無ければ「位相順」= (位相, 優先度) → Recipe 順のタイブレーク。
- 各ノードの宣言(requires/optional/produces/modifies/能力)と分岐マスク、位相+優先度、Recipe 上の位置。
- 検証で外れたノードと理由(compile のエラー文)、Recipe の構成エラー(anchor 不在)。
- 成果の配置(サイズ/整列/生成相)。
- 直近の Render: 選ばれた分岐、成果不足で飛ばしたノードと不足していた成果(`RenderPipelineExecution::skippedLastRender`)、宣言違反の累計。
RenderGraph 層(パス/リソース/バリア)は従来どおり `rendergraph.debug` / `rendergraph.dump`。

### 2-1-f. async compute(SSAO / Bloom。2026-09-22 実測で既定 Off)

- 機構: RenderGraph の `AsyncComputeScope`(スコープ内の compute パスが compute キューのバッチになる。バッチは**宣言順**で切れるので、
  重ねたいグラフィックス作業より**前に宣言**することが条件)。`r.SSAO.Async`(SSAO の 3 パス。Ssao ノードを AfterGBuffer+50 = Shadow の前へ移動)、
  `r.Bloom.Async`(ピラミッドを DOF 前の HDR から先に積み、合成は DOF/MB 後。`BloomPass::AddPyramidPasses / AddCompositePass` に分割)。
- 正しさ: `AsyncComputePipelineTest`(D3D12 デバッグレイヤ Full・on/off 交互・宣言違反 0・検証メッセージ 0)。
  2026-09-28 修正: Debug で失敗していた(SSAO async の `SsaoPrefilterDepths` が、readOnly DSV を含む深度の読み合併 =
  DIRECT_QUEUE_GENERIC_READ のまま compute キューで読んでいた)。RenderGraph は compute キューの読み手を和集合の compute 互換部分
  (`rhi::ComputeQueueCompatibleSubset`)へだけ遷移させ、後続のグラフィックスの読み手が和集合全体へ遷移し直す
  (`RenderGraphTest.AsyncComputeReadOfDepthExcludesDirectOnlyReadAccess`)。
- **実測**(`AsyncComputeBenchmark`、Sponza cooked 1080p、SSAO High + 影 + DOF 強制 + MB + SSR + TAA、4 構成を交互 4 ラウンド、
  GPU 壁時計中央値 n=96): 全 off 3.045ms / SSAO async 3.152 / Bloom async 3.133 / 両方 3.251ms。**どちらも悪化**。
  3ms 級のフレームではキュー跨ぎの固定費(フェンス・別サブミット・handoff バリア)が重なりの利得を上回る。UE が PC で async を既定 Off に
  している判断と同じ結果。よって**既定 Off**、機構と計測は残す。重いシーン(影 2ms 級・SSAO 1ms 級)や別 GPU で再測定して得が出たら On。

### 2-1-g. VisBuffer コンピュートリゾルブ(画素圧縮 + シェーダ毎 DispatchIndirect + async。2026-09-28)

- **旧**: 8x8px タイル分類(存在バケットのビットマスク)+ バケット数ぶんのタイルクアッド draw + PS の他バケット discard。
  混在タイルでは他バケットの画素ぶん PS が空回りし、バケット 32 以降はマスクの bit31 を共有していた。
- **現**: `VisBufferResolvePass`(C++)+ `Passes/VisBufferResolveBin.slang`(分類)+ `ZnShaders/Shading/VisBufferResolve.slang`
  (評価。cook 済みマテリアルが焼く)+ `ZnShaders/Shading/VisBufferResolveQuad.slang`(両者の契約)。
  1. 分類(1 スレッド = 1 quad): quad 内の画素を(バケット, カバレッジ)に分け、**128×128px タイル**ごとの (バケット, タイル) カウンタから
     順位を取る(wave 内の同じバケットは 1 回のアトミックに束ねる)。G-Buffer には触らない(背景 = RTV クリア済み。
     RT 兼 UAV の資源を最初に UAV で書くと inbox D3D12 のデバッグ層が ERROR 1422 を出すため、初期化はクリアかレガシー描画)。
  2. タイル方向 → バケット方向の排他プレフィックス → バケットごとの {先頭, quad 数} と **DispatchIndirect 引数**。
  3. quad コマンド(quad 座標 14+14bit + カバレッジ 4bit)を「バケット → タイル → 順位」へ散布。
  4. バケット(= リゾルブ CS)ごとに 1 回の `DispatchIndirect`。1 グループ = 64 レーン = 16 quad が同じシェーダで満杯
     (タイルを跨いで詰めるので端数はバケット末尾の 1 グループだけ)。
- **詰める単位が画素でなく 2×2 quad** なのは暗黙微分のため。グラフで加工した UV の `Sample()` は quad 微分に頼る(ノードの解析的微分は未実装)。
  SM 6.6 のコンピュート微分は 1D グループの連続 4 レーン = 2×2 quad なので、quad ごと詰めればラスタ PS と同じ規則になる。quad 内で別バケットの画素のレーンは
  HW の helper 画素と同じく、同じ quad のメンバーの三角形を自分の画素位置へ外挿して評価し、書かない。uv0 直結のサンプルと幾何スペキュラ AA は従来どおり解析的微分。
- **レガシー描画(非メッシュレット)はリゾルブより前**(G-Buffer をクリアして描く)。リゾルブの後ろにグラフィックスの G-Buffer 書き込みが残らないようにして、
  リゾルブを async compute にできるようにする。レガシーが勝った画素は、ラスタ直後に写した深度と現在の深度の**厳密比較**で除く
  (Greater テスト = 同値は負け)。比較はグラフィックスキューの `VisBufferResolveMarkLegacy` がマスクへ焼き、分類以降(async 可)は
  深度を読まない: 深度の読み合併に readOnly DSV が入ると D3D12 レイアウトが DIRECT_QUEUE_GENERIC_READ(direct キュー専用)になり、
  compute キューから読むと GPU-based validation に落ちるため(後に RenderGraph 側でも compute キューの読みを互換部分へ絞る修正をした = §2-1-f。
  マスク化はそのまま = 分類以降が深度を触らない方が遷移も少ない)。二相オクルージョンのインターリーブ順では相2 の後にリゾルブを 1 回だけ走らせ
  (旧: 相1 リゾルブ + 相2 追記リゾルブの 2 回)、深度が変わっていても相2 専用 payload がある画素はリゾルブ対象にする。
- **`r.VisBuffer.ResolveAsync`**(既定 1。2026-10-05 に 0 → 1): 分類 + リゾルブを compute キューへ。重ねる相手はシャドウのラスタで、そのため Shadow ノードを
  G-Buffer 直後(Decal/SSAO の前)に置く。compute キューは宣言順に直列なので、On のときはシャドウの meshlet カリング
  (`r.Shadow.Meshlet.Async`)をグラフィックスへ戻す。
- cook: リゾルブチャンク(`resolveShaderChunk`)の中身は CS(`CsMaterialResolve`)。ZnShaders の内容ハッシュが CacheStamp に入るので自動で再 cook される。
  再 cook 前の古い成果物(PS)は `MaterialShaderCache` が DXIL のシェーダ種別を見て無効を返し、レガシー描画に倒す(既定マテリアルの見た目に化けない)。
- 正しさ: `MeshletVisBufferGbvTest.ComputeResolveBinsMixedQuadsAcrossTiles`(301×203・quad 内のバケット境界・async でも同一)/
  `ComputeResolveSkipsLegacyAndBackgroundPixels`(レガシー除外 / 相2 payload / 背景不変・async)/ `ResolvePipelineRejectsStalePixelShaderCook`。
- **実測**(`AsyncComputeBenchmark.VisBufferResolveAsyncOnOffInterleaved`、Sponza cooked 1080p・リゾルブ 24 バケット・交互 4 ラウンド・中央値 n=96、3 回):
  async off 3.32〜3.39ms / on 3.15〜3.16ms(**−0.16〜−0.24ms**)。内訳は VisBufferResolve 0.56ms + 分類(Count)0.07ms、シャドウカスケード計 ~0.4ms。
  SSAO/Bloom の async(悪化)と違い得が出たが、既定は計測環境を増やすまで Off のまま。旧 PS リゾルブとの直接比較は未計測。
  2026-10-05 再計測(同ベンチ・3 回): async0 7.54〜7.59ms / async1 6.61〜6.73ms(**−0.81〜−0.97ms**)→ 既定 On。

### 2-1-h. VisBuffer の Hi-Z オクルージョン(二相・粗い mip の閾値。2026-10-01)
- **カリングのパス構成(2026-10-05。`MeshletRevision.md` B1-a)**: InstanceCull → CullScan → MeshletCull → CompactScan → CompactScatter。
  可視リストの全域クリアと詰めの計数パスは無い: 判定パスが予約スロットの全部へ必ず書き(落ちたら空きマーカー)、同じグループでブロックの生存数も数える。
  密リストで有効なのは `[0, 生存数)` と、ラスタの起動端数(4,096 グループの倍数への切り上げ分。走査パスが空きマーカーで埋める)だけ。
  それより先は未初期化なので、密リストを読む新しい経路は「payload の slot から読む」か「起動範囲を読む」のどちらかに限る。
  相2(DeferredCull → CompactScan2 → CompactScatter2)と影の一括カリングも同じ。`r.VisBuffer.OcclusionDebug` のときだけ全域クリアを積む。
- クラスタ・インスタンスの境界は量子化後の頂点(GPU が描く形)から作る(`MeshletRevision.md` A1)。
- hybrid(`r.VisBuffer.SwRaster 2`)のカリングは、密リストを **[HW 担当][SW 担当] の 2 区画**に詰める(`MeshletRevision.md` B4-a)。
  HW ラスタは HW 担当の数だけ先頭から、SW ラスタは SW 担当の数だけ `counters[16]` の位置から起動する。区画の中は予約スロット順。
  既定は HW のまま。hybrid も二相に対応した(2026-10-15。§2-1-l「hybrid の二相」。相2 の復活は全部 HW)。
- **二相**(`r.VisBuffer.Occlusion.TwoPhase`、既定 1。HW ラスタ = `r.VisBuffer.SwRaster 0` と hybrid(2)。全 SW(1)は単相):
  相1 = 前フレームの Hi-Z でカリングし、隠れたクラスタは退避 → 描く → 相1 の深度から今フレームの Hi-Z(`hzb1`)→
  相2 = 退避分を `hzb1` で判定し直して追記で描く。次フレームへ渡す Hi-Z は `hzb1`(相2 の復活分は次フレームの遮蔽物に入らない)。
  全 SW は単相で、動いて新たに見えたものが 1 フレーム遅れて出る(hybrid は 2026-10-15 から二相 = 相1 の SW の合成後の深度から `hzb1`)。
- **粗い mip の閾値**: 判定に使う mip の Hi-Z がこのテクセル数未満なら判定せず可視とする。
  - メインビュー `r.VisBuffer.Occlusion.MinHzbTexels`: **既定 1**(常に判定)。旧既定 32 は 2026-07-16 の過剰カリング(超横長の
    解像度で、粗い mip の判定に落ちた可視物が深度・次フレームの Hi-Z から欠けて消え続ける)の緩和策だった。その後 07-19 に Hi-Z を
    2 冪サイズに固定(`HzbPass::HalfDimension`。非 2 冪では端の列・行が欠ける)しており、これが根因だったとみているが因果は未確定。
  - 下げた根拠(2026-10-01): Sponza 5 視点で閾値 1 にしても二相・単相ともオクルージョン OFF と絵が変わらない(変化 ≤0.008%、
    最大差 13/255)。視点 `-8 1.6 -2.5 -90 -5` で遮蔽と判定されたクラスタは 47 → 80(`r.VisBuffer.OcclusionDebug` の集計)。
    テスト `MeshletVisBufferTest.StaticCameraOcclusionConvergesToNoOcclusionAtFinestThreshold`(320×136・閾値 1・静止 4 フレームの
    全フレームの深度が OFF とバイト一致。判定の走査で最後の行・列を読まない変異で落ちる)。
    未検証: 動くカメラ・動体、SW / hybrid(単相)、正射影ビューでの閾値 1 の実描画。旧不具合そのもの(粗い mip × 巨大な範囲 ×
    画面端)は合成シーンで再現できていない(Hi-Z を非 2 冪へ戻してもこのテストは落ちない)。
  - シャドウ `r.Shadow.Meshlet.Occlusion.MinHzbTexels`: **2026-11-03 に既定 32 → 1**(ユーザー承認)。受光面の再投影(2026-10-13 に既定 2。
    `ShadowReceiverReprojectionGpuFit.md` §7・§8)の上で、受光面の判定を切った画と直接光だけの画で差 ≤ 1/255(止まった画: Venice c01〜c03。
    カメラを動かした 49 フレーム: Venice c01〜c03・Sponza・distant-shadows)、受光面で落ちるクラスタが 10〜23% 増え、GPU −0.22〜−0.34 ms
    (`MeshletCookQuality.md` §76.1・§77.1)。旧既定 32 は再投影より前の検証の前提のまま残っていた。
- **判定の矩形の 2 つの修正**(2026-10-14。メインビューだけ。**既定 1**(2026-10-14 ユーザー決定で 0 → 1)。`MeshletCookQuality.md` §28・§28.8):
  - 値は粗さの閾値 `occlusionMinHzbTexels` の上位 2 bit で運ぶ(`kHzbProbeClampToScreen` = bit31 / `kHzbProbeExactSphere` = bit30。
    下位 bit が閾値のまま。`MeshletCullMath.slang` の `FinishHzbProbeSetup` / `ComputeHzbProbe`)。影のビューは立てない。
  - `r.VisBuffer.Occlusion.ClampToScreen 1`: 球の矩形が画面からはみ出すクラスタも、画面の中の部分の矩形で判定する(従来は reason 4 =
    判定せず可視)。**二相のときだけ立てる**: 相1(前フレームの Hi-Z)で、前フレームの画面の外の部分が今フレームに見えていても、相1 で
    落ちた物は相2 が今フレームの Hi-Z(画面の外 = 視錐台の外)で判定し直す。全部が画面の外なら従来どおり判定しない。
  - `r.VisBuffer.Occlusion.ExactSphere 1`: 透視の球の画面の矩形を、球を包む立方体の 8 隅ではなく球の接線から厳密に求める
    (`SphereNdcBounds`。x / w の極値 = 2 次方程式の根。行列の行は基底ベクトルとの mul で取る)。球が w > 0 の側に収まらないときは 8 隅へ戻る。
    正射影のメインビュー(`orthoLod`)は `ComputeHzbProbeOrthoReverseZ` を通り、この bit を見ない(8 隅のまま。軸に沿った正射影では 8 隅の矩形 = 球の厳密な矩形)。
    ClampToScreen は透視・正射影で共通の尾部(`FinishHzbProbeSetup`)で効く。影のビュー(`occlusionOrtho`)には立てない。
  - Venice c01(AA 無し・T 1)で主ビューの三角形 3.88M → 2.80M(両方)、遮蔽なしとの画の差は既定と同じ。
    テスト `MeshletCullMathCpuTest.ComputeHzbProbeExactSphereAndClampToScreen` と
    `MeshletVisBufferTest.StaticCameraOcclusionWithScreenClampAndExactSphereConverges`(既存の収束テストを両方の bit で)、
    `TwoPhaseRescuesScreenClampedClusterWhenCameraPans` / `...WhenOrthoCameraPans`(相2 の拾い直し。透視・正射影)、
    `MeshletCullMathCpuTest.ComputeHzbProbeOrthoReverseZWithScreenClampAndExactSphereBits`。
    既定化の前の確認(§28.8): c01 の動くカメラ 161 フレームで 0/0 と 1/1 の画が全フレーム一致(固定の時間刻み・AA 無し)、RenderChecks 通過。
    未検証: 正射影ビューの実アセットでの撮影(ランタイムに正射影へ切り替えるコンソールの入口が無い。GPU テストの合成シーンだけ)、SW / hybrid(単相 = ClampToScreen は立たない)。
- **判定の細かさと分類の診断**(2026-10-15。主ビューだけ。`MeshletCookQuality.md` §31):
  - `r.VisBuffer.Occlusion.ProbeTexels N`(0〜63。**既定 4**。2026-10-15 にユーザー決定で 0 → 4。0 = 従来):
    - 「矩形が 1 辺 N テクセル以内に収まる最も細かい mip」で判定し直す。値は `occlusionMinHzbTexels` の bit 24..29(`kHzbProbeSpanShift`。粗さの閾値は下位 24 bit)。
    - `IsOccludedByHzb` は常に従来の mip で判定し、隠れなかった物だけを `IsOccludedByRefinement` が N の mip で判定し直す(相1・相2 とも)。細かい mip の範囲は粗い範囲の部分集合なので、結果は初めから N で判定したのと同じ。
    - 透視と正射影の主ビューで効く。正射影は `ComputeHzbProbeOrthoReverseZ`(8 隅の矩形・隅の最大深度)で判定し直す。mip の選び方は投影によらない共通の尾部(`FinishHzbProbeRect` = UV の矩形の大きさで選ぶ)。
      影のビュー(`occlusionOrtho`)は対象外: bit を立てるのは GBufferNode だけで、シェーダも `IsOccludedByHzb` で bit を外し、`IsOccludedByRefinement` は影では判定しない。
    - N = 4 は Nanite の「4×4 以下になる最も細かい mip」(Karis 2021)に当たる。c01 で三角形 −8.2%・GPU −0.09 ms・画は不変。
  - `r.VisBuffer.Occlusion.VertexRefine 1`:
    - 判定のカーネルの最後で、球で隠れなかった生き残りを、頂点を投影した矩形と最も近い頂点の深度で判定し直す。グループの 64 スレッドを 8 スレッド × 8 クラスタに分けて頂点を分担し、groupshared で畳む(`IsOccludedByVertexRefineGroup`。グループの全スレッドが分岐の外で呼ぶ)。
    - 相1 は退避へ移し(単相は落とす)、相2 は復活させない。スキン・風・インポスタと正射影・影は球のまま。
    - 矩形は Hi-Z の mip 0 の 1 テクセル + 相対 1e-3 だけ外へ広げる(TAA のジッタ。Hi-Z の元の深度はジッタ付き、判定はジッタなし)。深度は相対 2^-10 手前へ広げる。
    - c01 で三角形を ProbeTexels 4 と合わせて −21% にするが、頂点を読む費用(+0.3 ms)がラスタの得(−0.2 ms)を上回る。
    - クラスタの AABB を cook で持つ形(Nanite と同じ)が次の候補(未実装)。
    - **VertexRefine は opt-in のまま**(2026-10-15 ユーザー決定。三角形 −21% だがカリング +0.31 ms で GPU 赤字)。代案 = cook でクラスタの AABB を持つ方式は未決定。
  - `r.VisBuffer.ConeCull 0`: 計測用。主ビューの法錐カリングを切る。
  - `r.VisBuffer.OcclusionDebug 2`: 分類の診断。debug の経路で、遮蔽の判定まで来たクラスタごとに次を記録し、度数を `[OcclusionClass]` のログへ出す。
    - 今の判定と代わりの判定(細かい mip・頂点の矩形・頂点の AABB・インスタンスの球 / AABB)の結果。
    - 遮蔽なしの VisBuffer に画素を持つか。
  - テスト:
    - CPU: `MeshletCullMathCpuTest.ComputeHzbProbeTexelSpanBits` / `ComputeHzbProbeOrthoReverseZTexelSpanBits`(正射影) / `ComputeHzbProbeFromPointBoundsContainsPointsAndNearestDepth`。
    - GPU: `MeshletVisBufferTest.StaticCameraOcclusionWithVertexRefineAndProbeTexelsConverges`(収束テストのシーンにオクルーダのすぐ後ろの隠れた小クアッドを足した) / `TwoPhaseRescuesScreenClampedClusterWhenCameraPansWithVertexRefine`。
    - GPU(既定 4 の確かめ): `StaticCameraOcclusionWithDefaultProbeTexelsConverges` / `OrthoStaticCameraOcclusionWithProbeTexelsConverges`(正射影。オクルーダの縁のすぐ内側の小クアッドが 4 で落ち、bit なしでは落ちない) /
      `TwoPhaseRescuesScreenClampedClusterWhenCameraPansWithProbeTexels` / `...WhenOrthoCameraPansWithProbeTexels`。
- **クラスタの箱による遮蔽の判定**(`r.VisBuffer.Occlusion.ClusterBox`。2026-10-15 設計・opt-in で導入 → **2026-11-09 に既定 1**(ユーザー決定。`MeshletCookQuality.md` §116.8)。0 = 球だけ(旧既定)。結果は `MeshletCookQuality.md` §32):
  - 狙い: 球が保守的で残るクラスタ(§31.2 の「球が保守的」「両方が要る」)を、頂点を読む VertexRefine ではなく、cook で持つクラスタの箱の 8 隅で落とす
    (Karis 2021 の Nanite もクラスタの箱で遮蔽を判定する)。変えるのは**遮蔽の判定の境界だけ**。LOD 選択の球(誤差の投影)・視錐台・法錐・寄与は球のまま。
  - **cook のデータ** `MeshletOcclusionBox`(8 B / クラスタ。クラスタ番号並列):
    - 中身: 量子化後の頂点(GPU が描く位置。`FinalizeMeshletBoundsForQuantization` が球を作るのと同じ `drawn`)のローカル AABB を、そのクラスタの描画の球
      (`StaticMeshMeshlet` の center c / radius r)の外接立方体 [c − r, c + r] を各軸 255 等分した格子へ**外向きに**丸めた u8 × 6。
      word0 = minX | minY << 8 | minZ << 16 | maxX << 24、word1 = maxY | maxZ << 8(上位 16 bit は 0 = 予約)。
    - 復号: `lo = c + r·(q·(2/255) − 1)`(cook と GPU で同じ式)。cook は復号した箱が全頂点を含むことを float の同じ式で確かめ、足りない軸は 1 段外へ。
      端(q = 0 / 255)でも含めない(球の外に頂点がある)クラスタは minX > maxX の「箱なし」= 球だけで判定。GPU は演算の丸めの差(FMA の有無)の分として
      r·2^-12 + max(|lo|, |hi|)·2^-18(軸ごと。原点から遠いローカル座標では 8 隅の変換 c0·x + c1·y + c2·z + c3 が大きな項の打ち消しになり、
      ラスタの頂点の変換も独立に同じ大きさの丸めを受けるので、その数 ulp を局所の箱で先に覆う。Codex 実装レビューの指摘)だけ外へ広げる。
      GPU は復号した lo / hi を**中心・半幅へ変換しない**(遠い座標の細い箱で丸めにより縮む = Codex 設計レビューの指摘)。8 隅は lo / hi の成分を選んで作る。
    - 精度: 1 段 = 球の直径の 1/255。サイズ: 8 B / クラスタ(ヘッダ 32 B + カリング情報 48 B の 1 割。頂点・三角形を含むメッシュ全体での割合は §32 で実測)。
    - 置き場所(凍結の 32 B ヘッダ・48 B のカリング情報・`MeshProduct` / `MeshStreamingRootLayout` のレイアウトは変えない = ProductVersion は変わらず、他の資産の再 cook は要らない):
      - 非ページ化: 新しい bulk の行 `mesh_bulk::kMeshletBoxes`(15。`kCount` 16。描画グループ)。要素数 = メッシュレット数。行が無い(古い cook)= 箱なし。
        数が合わない行は破損としてエラーを出し、箱なしで描く(メッシュのロードは失敗させない。階層の木と同じ扱い)。
      - ページ化: 根ブロックのストリーミングヘッダの直後(N × 8 B を 16 B 境界へ)。cook がヘッダの flags の bit1(`kMeshStreamingHeaderFlagClusterBoxes`)を立て、
        `clusterDataOffset = streamHeaderOffset + 16 + Align16(N × 8)`。古い cook は bit1 なし・従来の配置。ロード時の検証(`ValidateMeshStreamingRootLayout`)は
        bit と区画の大きさの一致を確かめ、食い違いは破損(ロード失敗)。ストリーマが実行時にヘッダを書き直すときも bit1 を保つ。
        根の予算はクラスタデータだけを数えるので、箱を足してもページ分けは変わらない(ページ本体はバイト一致)。
      - GPU のメッシュレットバッファ: どちらも「カリング情報の直後の 16 B のストリーミングヘッダ」の**直後**に置き、ヘッダの bit1 で有無を示す
        (非ページ化は `StaticMeshRenderResource` がヘッダ {0, 0, 0, bit1} と箱を書き、階層の木はその後ろへずらす。木の位置はメッシュレコードが持つ)。
        シェーダは `cullInfoOffsetBytes + N·48 + 16 + m·8` で読む。メッシュレコード・インスタンスレコード・`MeshletGpuScene.slang` は変えない(マテリアルの再 cook は要らない)。
  - **判定**(`MeshletCull.slang`。主ビューの透視と正射影。純関数は `MeshletCullMath.slang`):
    - 球の判定(従来の mip → ProbeTexels の細かい mip)で隠れなかったクラスタだけ、箱を判定と同じ時刻の変換(相1 = 前フレームの変換と prevViewProj、
      相2 = 今フレームの変換と今フレームの行列)で 8 隅を変換・投影し、矩形と最も近い深度を出す。隅は復号した lo / hi の成分の組(8 通り)をそれぞれ変換する。
    - 正しさの根拠: アフィン変換(非一様スケール・せん断・鏡映を含む)は箱を平行六面体へ写し、その中の点の投影は隅の投影の凸包に入る(w > 0 の側で射影は凸性を保つ)。
      reverse-Z の z/w(透視)・z(正射影)は w > 0 の側で 1 次分数 = 平行六面体の上の最大は隅。隅のどれかが w ≤ 1e-6 なら箱では判定しない(球の結果のまま)。
    - 矩形と深度の余裕・尾部は VertexRefine と同じ `ComputeHzbProbeFromPointBounds`(Hi-Z の 1 テクセル + 相対 1e-3 の余裕 = TAA のジッタ、深度は相対 2^-10 手前)→
      `FinishHzbProbeSetup`(ClampToScreen・ProbeTexels・粗さの閾値の bit がそのまま効く)。mip は ProbeTexels の細かい mip で 1 回だけ読む。
    - 相1 で箱で隠れた物は、二相なら退避(相2 が今フレームの Hi-Z で球 → 箱の順に判定し直す)、単相は落とす。debug(`OcclusionDebug`)の経路では使わない。
    - 対象外(球のまま): スキン(インスタンス球で代用している)・インポスタ・影のビュー(`occlusionOrtho`)。風の植生は箱の各辺を風の変位の上界
      (`FoliageWindBoundsSlack`。球に足すのと同じローカルの量)だけ広げて使う。箱の無いメッシュ(古い cook・DAG なし)と箱なしのクラスタは球だけ。
    - 球と箱の組み合わせは「どちらかで隠れれば隠れている」(どちらも幾何を包む)。矩形の共通部分で 1 回だけ判定する形は今回入れない。
  - CVar `r.VisBuffer.Occlusion.ClusterBox`(0 / 1。既定 1 = 2026-11-09 から。0 = 球だけ)= 定数 `occlusionClusterBox`。GBufferNode が主ビューだけ立てる。箱の無い古い cook は 1 でも球のまま(壊れない)。
  - 結果(Venice c01・T 0.95・AA 無し。`MeshletCookQuality.md` §32): 主ビューの三角形 −12.3%(既定 = ProbeTexels 4 に対して)、画は既定と一致、
    GPU は差なし(カリング +0.04 ms・ラスタ −0.04 ms)。cook の増分は箱を持つメッシュの 0.21%(8 B / クラスタ)。
  - 合否のテスト(Codex 設計レビューの指摘で明記。わざと壊して落ちることも確かめる):
    - cook(CPU): 復号した箱が量子化後の全頂点を含み、格子 1 段より緩くない / 原点から遠い細い箱・半径 0・球の外の点(箱なし)/ cook の決定性 /
      非ページ化の書き出し → 読み込みの一致・行の無い・空の行は箱なし / ページ化の番号の振り直し(箱[新] = 元の箱[元の番号])・ヘッダの bit1・ページ本体と箱なしの並びとの一致 /
      並びと bit の食い違いの拒否 / ストリーマが実行時に書き直すヘッダでも bit1 が残る。
    - 判定(CPU、Slang の純関数): 8 隅の矩形が箱の中の全点(頂点)の投影を含み、最も近い深度が全点の深度以上(reverse-Z)/ 非一様スケール・鏡映・せん断 /
      正射影 / 隅が w ≤ 0 なら判定しない / 遠い座標の細い箱でも縮まない。
    - GPU: 収束テスト(全フレームの深度が遮蔽なしとバイト一致)で、球では落ちず箱で落ちるクラスタがあり ClusterBox で生存が減る(空振りでない)/
      カメラが動いたとき相2 が拾い直す / 箱の無いメッシュ(古い cook)は球だけで同じ結果。
    - 実装したテスト: `MeshletOcclusionBoxTest.*`(cook・読み書き・15 行の古い形式・ページ化)、`MeshletCullMathCpuTest.ClusterBoxCornersContainVerticesAndNearestDepth` /
      `ClusterBoxEdgeCases`、`MeshletVisBufferTest.StaticCameraOcclusionWithClusterBoxConverges`(透視・正射影・箱なしのメッシュ)/
      `TwoPhaseRescuesScreenClampedClusterWhenCameraPansWithClusterBox`、`MeshStreamerGpuTest.ClusterBoxFlagAndSectionSurviveRootUpload`、
      計測用 `MeshletOcclusionBoxAudit.DISABLED_CookedBoxSizeAndCoverage`。

### 2-1-i. 影の面の扱い(2026-10-01)
- **片面マテリアルは表面だけが影を落とす**(UE / Unity の既定・glTF の doubleSided = false と同じ)。両面マテリアル
  (`MaterialProduct::flags` bit0 = TwoSided)は裏表とも落とす。以前は全キャスターを cull None で描いていたため、
  向こうを向いた片面の板(glTF TextureSettingsTest の single-sided・NegativeScaleTest の back)が影を落としていた。
- 規約は `Renderer/Private/Shadow/ShadowDrawSupport.h` の `ApplyShadowCulling` 1 か所: 片面 = cull Back / 両面 = cull None。
  **ライト視点の基底は右手系**(`MakeLightView` に渡す right × up = back。CSM・スポット・ポイント 6 面。2026-10-10 に鏡映から直した)なので
  表の判定は本描画と同じ(非鏡映インスタンスは反時計回りが表)。ライト基底の向きを変えるときはここの符号も反転する。
- レガシー経路: 「洗い済み」packet の `sortKey` = `ShadowCullVariant`(片面 / 片面・鏡映 / 両面)。パス側(CSM・スポット・ポイント距離)は
  3 種の共通 PSO(`ShadowPipelineSet`)を切り替える。Masked/WPO のマテリアル別シャドウ PSO も (鏡映, 両面) ごとに作る
  (`MeshMaterialBinding::shadowMirroredPipeline` / `shadowDistanceMirroredPipeline`)。
- メッシュレット経路: `MeshletShadowRaster` は鏡映インスタンスの添字を入れ替え(本描画と同じ)、片面スロット = cull Back の PSO・
  両面スロット = cull None の PSO の 2 回 dispatch(`twoSidedPass`。VisBufferPass と同じ形)。
- 影響: 片面で作られた一枚板(カーテン・旗・葉)は裏側からの光では影を落とさない。必要なら素材を Two Sided にする(UE と同じ運用)。

### 2-1-j. SSR のレイ一覧と 2×2 の共有(2026-10-05)
- 構成(`Lighting/SsrPass` + `Passes/Ssr.slang`): ClearRays → **Classify**(1 スレッド = 2×2 画素)→ BuildRayArgs → **Trace**
  (一覧のレイだけ `DispatchIndirect`。64 本 / グループ、X は 32768 で折り返して Y へ)→ Resolve → Temporal → ColorCapture。
- 分類: SSR が要る画素(空でなく粗さ ≤ `r.SSR.MaxRoughness`)のレイを一覧へ積み、要らない画素のヒットレコードは空にする。
  粗い面(`r.SSR.QuadShareRoughness`、既定 0.25 以上)で 4 画素が**同じ 1 枚の面**なら 1 本を共有する(発射元は 2×2 内をフレームごとに巡回)。
  面の判定は深度だけで行う(G-Buffer 法線は法線マップ込みで揺れる): ① reverse-Z 深度は平面ならスクリーン線形 = 4 隅が平面、
  ② 左上・右下を頂点とする 2 枚の三角形の幾何法線がどちらも G-Buffer 法線と大きく違わない(段差では視線方向へ倒れる)、③ 法線の折れ目がない。
  一覧の位置は wave 単位で 1 回の atomic で確保する。共有したレイは 2×2 の全画素へ同じレコードを書く。
- ヒットレコードは 2 枚: {交点の色, 信頼度}(RGBA16F)と {交点の world(unjittered 復元), pdf}(RGBA32F。pdf 0 = 色なし)。交点の world と
  前フレーム HDR を交点の再投影位置で引いた色はトレースが**レイ 1 本につき 1 回**求め、Resolve は近傍のレコードを読んで
  D_local / pdf で重み付けするだけ([Stachowiak 2015] の近傍レイ再利用)。粗さ上限のフェードは Resolve が**出力画素の粗さ**で掛ける
  (共有レイで 2×2 に段差を出さない)。
- 実測(Sponza 1080p・Profile・`rendergraph.dump`): SSR 合計 1.32 → 0.79ms(Trace 0.93 → 0.39、Resolve 0.22 → 0.16、Classify +0.06)。
  共有しない場合でも一覧化だけで Trace 0.93 → 0.60(空・粗すぎる画素を wave から外せる)。
- 試して取り下げたもの(SSR 項の画像比較で反射が欠けた): 粗いレイの歩数を絞る(0.5 倍で反射の平均 −40%)、粗いレイの交点の最終判定を
  Hi-Z mip0(半解像度)で行う(−18%)。走査の反復の大半は交点付近の全解像度の詰めで、ここを削ると当たるべきレイが外れる。
- テスト: `SsrPassTest.QuadSharedRaysMatchPerPixelRaysOnRoughFloor`(共有でレイが 1/4・見た目の平均が変わらない)/
  `QuadSharingDoesNotCrossNearbyParallelSurfaces`(列の段差)/ `QuadSharingDoesNotCrossASingleCornerPixelSurface`(右下 1 画素の段差)。
  レイ数は `SsrPass::LastRayArgs()` を読み戻す。

### 2-1-k. 手続きスカイの IBL の焼き直し(2026-10-05)
- `SkyLightFeature::CaptureFromSkyView`(SkyView LUT → キューブ → SH9 + GGX プリフィルタ)は**空の入力が変わったフレームだけ**焼く。
  入力 = `SkyAtmosphereConstants` から視線行列・画面解像度・パディング・カメラ位置を除いたもの(大気の媒質・太陽の方向と照度・LUT の寸法)+
  カメラの高度(焼いたときから 10 m 以上動いたら焼き直す。SkyView LUT は地表の真上と太陽の方向が基準なので、視線の向き・水平位置には依らない)。
  1 フレームに判定するのは最初のビューだけ(SkyLight はシーンに 1 つ)。外部キューブを焼いたら手続きの記録を無効にする。
  `SkyLightComponent` の 強さ × 色・下半球の黒(`SetProceduralScale`。`SkyLight.md`)も鍵に含める(値を変えたフレームに焼き直す)。
- 止まった空では 1080p で約 0.96ms(プリフィルタ 0.9 + SH + キューブ展開)が消える。時刻を動かすと毎フレーム焼く(従来どおり)。
- 焼き直しを飛ばしたフレームは import しない。結果は直前のキャプチャが `PublishForBindlessReads` で SRV へ公開した状態のまま読まれる。
- テスト: `SkyLightUnitsTest.ProceduralSkyRecapturesOnlyWhenTheSkyInputsChange`(LUT だけ差し替えて SH が変わらない = 焼いていない、
  視線・解像度・水平位置・数 m の上下では焼かない、高度 28 m・太陽・媒質で焼く、同じフレームの 2 つ目のビューでは焼かない)。

### 2-1-l. SW ラスタの wave 詰め(2026-10-15。opt-in・既定 Off)
- **CVar**: `r.VisBuffer.SwRaster.WavePack`(主ビュー hybrid の SW ラスタ)/ `r.Shadow.Meshlet.SwRaster.WavePack`(影の SW ラスタ)。どちらも既定 0。
  そもそも SW ラスタ自体が既定 Off(`r.VisBuffer.SwRaster 0` / `r.Shadow.Meshlet.SwRaster 0`)なので、既定の描画には効かない。
- **問題**: 主ビューの `CsVisBufferSwRaster` は 1 グループ 128 スレッド = 1 クラスタ・1 スレッド 1 三角形。三角形が 128 より少ないクラスタでは
  レーンが遊び、4 本の wave がそれぞれ同じ前処理(可視リスト → インスタンス → ヘッダ → スロット表)を繰り返す。影の `CsShadowSwRaster` は
  32 レーンで 1 クラスタ(1 グループ 4 クラスタ)を回すので、遊ぶのは 32 の倍数に満たない最後の周回だけ。
- **手法**(出典: Brian Karis "Variable sized work"(2026)の wave 内の仕事の再配分。コードは写していない): 1 グループ 64 スレッドで 4 クラスタ。
  持ち主 = `thread % 16 == 0` のスレッド(クラスタ c = thread / 16。wave のレーンの並びに依らない = wave32 なら 1 wave に 2 クラスタ、wave64 なら 4、
  wave16 なら 1)。持ち主だけが前処理をして仕事の数(頂点・三角形・影はタイルの印も)と小さい状態(ヘッダ・スロット・ラスタのフラグ)をレジスタに持ち、
  インスタンスのレコード(資源の参照を含む)だけ groupshared へ置く。wave 内の包含プレフィックス和(`WavePrefixSum`)で仕事に通し番号を振り、
  持ち主の包含和と状態はループの前に一度だけ `WaveReadLaneAt`(一様な lane)で全レーンへ配る。通し番号 item の持ち主は包含和との比較(高々 3 回)。
  持ち主のレーンは `WaveActiveBallot` 1 回のビットから求める。頂点の変換結果はクラスタごとに groupshared(主ビューは {固定小数点の位置, z} 12B +
  near より奥の 1 bit。near をまたぐ三角形は頂点の段と同じ関数で clip 位置を計算し直す)。
- **一致**: ラスタ・投影・near クリップ・payload・タイルの印は旧版と同じ関数で、64bit 最大値 / 32bit 最小値 / OR のアトミックは順序に依らない
  = VisBuffer・深度・影マップは旧版とバイト一致(下のテスト)。詰めた後は 1 つの wave に別クラスタの資源の index が混ざるので、
  `MeshletData()` / `Vertices()`(nonuniform)を使う。起動の引数: 主ビューはカリングのビューの `swClustersPerGroup = 4`(GBufferNode が
  `VisBufferSwRasterPass::SwClustersPerGroup()` をラスタの版と同じフレームで入れる)、影は旧版も 4 なので同じ。全 SW(`r.VisBuffer.SwRaster 1`)は常に旧版。
- **踏んだ罠**(DXC の最適化と wave 演算): 「持ち主ならレーン + 1、でなければ 0」を `WaveActiveMax` で取ると、`&&`(Slang は短絡評価)や条件から
  DXC が分岐を作り、wave 演算を分岐の両側へ複製した = 持ち主でないレーンは片側のレーンだけの結果(0)を受け取り、旧版と全く違う絵になった
  (`dxc -dumpbin` で確認。バイト一致のテストで検出)。wave 演算の引数に分岐を生む条件を入れず、`WaveActiveBallot` 1 回にした。
- **事前の計測**(Venice c01・AA 無し・既定の T と遮蔽・pool 512・起動時から固定の時間刻み。主ビュー hybrid + 影 SW。`[MeshletStatsSw]` = stats.Meshlet の
  SW 担当の内訳): 主ビューの SW 担当 8,360 クラスタ / 847,550 三角形(平均 101.4。113〜128 三角形が 58%)。旧版のレーンの埋まり方は
  三角形の段で 79%(128 レーン中)、仕事のある wave32 の中では 94%。頂点の段は 75%(平均 95.5 頂点)。影の SW 担当(カスケード 0〜3)は
  950 / 2,480 / 6,546 / 6,987 クラスタで、32 レーン単位の埋まり方は 94〜96%。GPU(rendergraph.dump × 10 の中央値): `VisBufferSwRaster` 0.130 ms
  (+ `VisBufferSwClear` 0.042 + `VisBufferSwMerge` 0.047)、`MeshletShadowSwRaster` 4 カスケード計 0.231 ms(+ クリア 0.048 + タイル一覧 0.035)。
  GpuFrame(~11.0 ms)に対して主ビューの SW 一式 2.0%・影の SW 一式 2.8%。
- **結果**(同条件の ABBA 4 往復 = 各構成 8 run。GpuFrame は二峰なので峰ごとの run の中央値。生データ `E:/Temp/tb/swp_abba/`):

  | 構成 | GpuFrame 高い峰(n)| 低い峰(n)| SW ラスタのパス |
  |---|---|---|---|
  | A 既定(HW だけ・二相) | 11.036(7)| 10.159(1)| — |
  | B 主ビュー hybrid・WavePack 0 | 11.081(7)| 9.925(1)| 0.130 ms |
  | C 主ビュー hybrid・WavePack 1 | 11.147(8)| —(0)| 0.166 ms |
  | D 影 SW・WavePack 0 | 11.152(7)| 10.075(1)| 0.231 ms(4 カスケード計)|
  | E 影 SW・WavePack 1 | 11.291(7)| 10.191(1)| 0.337 ms |

  wave 詰めは主ビュー +0.036 ms(+28%)・影 +0.106 ms(+46%)で**遅い**。最初の版(仕事ごとに二分探索 + 毎回のシャッフル、主ビューは clip 位置も
  groupshared に置いて 1 グループ 16KB)は主ビュー 0.414 ms・影 0.364 ms だった(`E:/Temp/tb/swp_abba_v1/`)。状態の配布をループの外へ出し、
  groupshared を 6KB に減らして縮めたが、旧版には届かない。→ **既定は変えない**(opt-in のまま残す)。
- **遅い理由の見立て**(未検証の推定を含む): SW 担当の三角形の大半は画素中心を 1 つも含まず矩形の判定で終わる = 1 三角形の仕事がごく小さいので、
  仕事の再配分の手間(持ち主の選択・groupshared のインスタンスのレコードの読み・nonuniform の資源の読み)がレーンの遊びの解消より大きい。
  旧版はクラスタ = グループなので資源の参照・行列が一様(スカラー)で済み、頂点の段で 1 wave がまるごと遊んでもすぐ抜ける。
  wave 内で仕事を詰める手法が効くのは、仕事 1 つが重く(画素の多い三角形など)、遊ぶレーンの割合が大きい場合と見ている。
- **hybrid が HW だけより遅い理由の見立て**: 主因は **hybrid が単相の遮蔽になること**(二相は `r.VisBuffer.SwRaster 0` のときだけ)。
  c01 の描画量(stats.Meshlet): A(HW・二相)= 33,728 クラスタ / 3.20M 三角形、B(hybrid・単相)= 42,400 / 4.07M(+26% / +27%)。
  B の HW 担当は 34,040 / 3.22M = A の全量とほぼ同じで、B の SW 担当(8,360 / 0.85M)は二相なら遮蔽で落ちていた分にほぼ相当する。
  そのため B の HW のラスタ(`VisBufferRaster`)は 1.165 ms で A(1.143 ms)より減らず、SW 側の 0.22 ms(ラスタ 0.130 + 64bit バッファの
  全画面クリア 0.042 + 合成 0.047)がそのまま上乗せになる(GpuFrame は高い峰で +0.04 ms・範囲は重なる)。加えて、HW のメッシュシェーダにとって
  投影半径 8px 未満のクラスタはもともと安い(推定。RTX 3070。`meshlet-revision-traps` の「全部 SW は HW と同等か遅い」と同じ向き)。
  SW を得にする順は、(1) hybrid を二相に対応させる(SW を相 2 の追記にも使う)、(2) クリアと合成の固定費を減らす、(3) しきい値を下げて画素より
  小さい三角形のクラスタだけを SW に回す、と見ている(いずれも未検証)。影は単相・二相の差が無い(カスケードの描画量は A と同じ)が、
  HW のカスケード計が −0.25 ms 減るのに SW 一式が +0.31 ms(GpuFrame +0.12 ms。`ShadowSwRasterSpeedup.md` §4.1 の「得失ほぼ 0」と同じ)。
- **c01 の実機での一致の確認**: 主ビュー B / C を Meshlet 表示(`viewport.viewmode 15` = payload のクラスタで色分け)で撮ると PNG がバイト一致。
  通常表示と LightingOnly(30)は同じ構成の撮り直しでも 372〜19,106 画素が最大 8/255 以内で揺れる(固定の時間刻みでも決定的でない)ため、
  B / C・D / E の差(同じく最大 8/255 以内)はこの揺れと区別できない = 影の一致は実機の画では示せていない(GPU テストで見ている)。
- テスト: `MeshletVisBufferTest.SwRasterWavePackMatchesPerClusterKernel`(三角形 1・2・17・31・32・33・63・64・65・96・127・128 のクラスタを混ぜた
  格子 ~520 個、鏡映・両面の裏、SW 担当 2.7 万 = 起動の 2D タイル化・最後のグループの端数。視錐台の 1 面を替えて画面に写る格子の一部を落とし、
  埋める側のカリングの密リストではそれが SW 区画の後ろに残る。near クリップの経路を強制した版も。SW の画素 17 万・インスタンス 332)/
  `SwRasterWavePackMatchesOnCookedAssets`(cook 済みの実メッシュ 96 個 × 6 距離・T 0.8・しきい値 8px。SW 担当 1,256 クラスタ)/
  `MeshletVisBufferGbvTest.SwRasterWavePackNonUniformAndMatches`(GBV 付き・頂点 / メッシュレットのバッファが別の 2 メッシュを 1 グループに混ぜる)/
  `ShadowSwRasterWavePackMatchesPerClusterKernel`(影マップのビット一致)/ `MeshletShadowSwRasterIgnoresStaleListTail`(両方の版)。
- わざと壊して落ちること(Profile): 持ち主の取り違え(境界の比較を `>` に)・三角形の最後の半端な周回を描かない・SW 区画の後ろを読む
  (区画の上限を外す / 分類の確認も外す)→ 主ビューのテストが落ちる。影の持ち主の取り違え・三角形の端数 → 影のテストが落ちる。
  頂点の最後の半端な周回を変換しない故障は**落ちない**: 投影されなかった頂点は「near より奥」の印が立たず、その三角形は clip 位置を計算し直す
  経路で正しく描かれる(結果は同じで遅くなるだけ = 正しさの故障ではない)。nonuniform を外す故障も落ちない(下)。
- 未検証: wave64 / wave16 の GPU での実行(RTX 3070 = wave32 だけで確かめた)。影のタイルの印そのもの(合成後の影マップで比べている。
  余分な空タイルの印は検出できない = 合成が何も書かないので絵は同じ)。**nonuniform の付け忘れは GBV のテストでは検出できない**: 詰めた版から
  nonuniform を外す(一様のアクセサにする)故障を入れても、この環境(RTX 3070・ドライバ 576.02)の GBV はエラーを出さず結果も一致した。
- **hybrid の二相**(2026-10-15 設計。上の見立ての (1)。主ビューの `r.VisBuffer.SwRaster 2` だけ。既定の描画 = HW だけは変わらない):
  - **組み立て**(GBufferNode): 二相の条件の「`r.VisBuffer.SwRaster 0` のときだけ」を「全 SW(1)以外」にする。順序:
    1. 相1 のカリング(前フレームの Hi-Z。隠れたクラスタは退避。生存は [HW 担当][SW 担当] の 2 区画 = 単相の hybrid と同じ詰め)。
    2. 相1 のラスタ = HW(HW 区画)→ SW のクリア → SW(SW 区画)→ **合成**(深度テスト Greater で HW のターゲットへ)。単相の hybrid と同じ 3 + 1 パス。
    3. (インターリーブ順なら)レガシーの描画。
    4. 今フレームの Hi-Z(`hzb1`)を**合成後の深度**から作る = 相1 の HW・SW(とレガシー)が全部入る。次フレームへ渡す Hi-Z も同じ `hzb1`。
    5. 相2 = 退避を `hzb1` で判定し直し、復活分を密リストの末尾へ追記して **HW で**追記描画する(今の `AddAppendPass` のまま。深度テストが
       相1 の SW の画素とも正しく前後を決める = 合成後の深度に対して描くので)。
  - **相2 は HW だけ**(SW 担当の大きさでも HW で描く)にする。理由:
    - 相2 でも SW を使うと、相2 の SW の画素を本体へ入れる**合成がもう 1 回**要る(全画面の固定費 = c01 で 0.047 ms。64bit バッファのクリアは
      相1 のバッファへ追記すれば 1 回で済むが、合成は相1 の後と相2 の後の 2 回)。合成を相2 の後の 1 回へまとめると、`hzb1` の元の深度に
      相1 の SW が入らない(Hi-Z が 64bit バッファも読む形にしない限り)うえ、インターリーブ順のレガシーの描画と「レガシーが勝った画素」の
      判定(深度の比較・相2 の payload)が SW の画素を知らない。
    - 相2 の復活数は静止カメラでは 0 に近く、動くときも相1 の生存より十分少ない(c01 の動くカメラで実測して記録する)。SW 担当の大きさのクラスタを
      HW で描く費用は、今の既定(全部 HW)と同じ。
    - 相2 の再判定(カリングのシェーダ・木の経路の散布)に分類を足さずに済む(相2 の生存は今も全部 HW 担当として詰めている)。
    - → SW の固定費(クリア 1 回 + 合成 1 回)は単相の hybrid と同じで、二相で倍にならない。
  - **密な slotClass の追記範囲**: 相2 が追記したスロット [n1, n1 + n2) の密な slotClass は今は書かれない(未初期化)。読むのは RasterClass の
    デバッグ表示だけ(ラスタは区画の起動範囲・追記の起動範囲しか読まない)なので絵は壊れないが、追記の詰め(木の経路 = bit の詰めの散布、
    平らな経路 = `MeshletCompactScatter2`)が hybrid のとき 0(HW)を書くようにする(「密な slotClass は [0, n1 + n2) で有効」に揃える)。
  - **統計**(stats.Meshlet): 相1 は `swSplit`(SW 区画の内訳)を立て、相2 は全部 HW として数える。
  - **ClampToScreen**(二相のときだけ立てる bit)は hybrid の二相でも立つ(相1 で落ちた物は相2 が拾い直すので、§2-1-h と同じ前提が成り立つ)。
  - **旧動作へ戻す入口**: `r.VisBuffer.Occlusion.TwoPhase 0` で hybrid も単相(旧と同じ: ClampToScreen も立たない)。hybrid だけの opt-out は足さない
    (hybrid 自体が opt-in。TwoPhase 0 は HW の経路も単相にするが、比べるときは同じ CVar で揃う)。
  - **全 SW(`r.VisBuffer.SwRaster 1`)は単相のまま**: 相2 を HW に回すと「全部 SW」でなくなる(計測・比較用のモード)。
  - 既知の制限(従来どおり): velocity は MS の再ラスタで描くので、SW の画素の深度と一致しない画素で欠ける(hybrid の既知の制限。二相でも同じ)。
  - **テスト**(GPU。GBufferNode と同じ順序をパスで組む = 既存の二相のテストと同じ形。木の経路と平らな経路の両方):
    - 静止カメラの収束: SW 担当の小さいクラスタの壁の後ろに HW 担当の大きい板、HW 担当の壁の後ろに SW 担当の小さい板、見える HW / SW の両方を置き、
      hybrid・二相の全フレームの深度が遮蔽なしの hybrid とバイト一致、VisBuffer の画素が同じ {インスタンス, クラスタ, 三角形} を指す。
      最終フレームで SW の壁の後ろの板が 1 つも描かれていない(相1 の SW が `hzb1` と次フレームの Hi-Z に入っている)。
    - カメラが動く: 前フレームで隠れていた SW 担当・HW 担当の物が見える場面で、二相の VisBuffer の画素が遮蔽なしと同じ {インスタンス, クラスタ, 三角形} を指し、
      相2 の復活が 0 でなく、復活に SW 担当の大きさの物を含む。深度は**許容差つき**で比べる(復活した SW 担当の大きさの物を、遮蔽なしでは SW、二相では HW が
      描く = 被覆は一致するが補間の深度のビット一致は保証されない。Codex 設計レビューの指摘)。同じ場面の単相の hybrid は一致しない(場面が空振りでない)。
    - 追記範囲の slotClass: 同じプールで先に「全部 SW 担当」のカリングを流して密な slotClass を 1 で汚しておき、`n2 > 0` を確かめてから
      [n1, n1 + n2) の全部が 0 であることを読み戻して見る(汚さないと、書かない故障でも偶然 0 で通る。Codex の指摘)。
    - わざと壊して落ちること: `hzb1` を合成の前の深度(HW だけ)から作る / 相2 の追記を飛ばす / 追記範囲の slotClass を書かない。
      GBufferNode の組み立ての順序そのものはパスのテストでは通らない(テストが同じ順序を組む)ので、c01 で「`hzb1` を合成の前の深度から作る」故障を
      入れて相2 の復活と主ビューの描画量が増えることも 1 回確かめる。
    - 未検証のまま残すもの(Codex の指摘): インターリーブ順のレガシーの判定。深度の写し(`AddCaptureDepthPass`)は `rasterize`(HW + SW の合成)の後に
      置かれていて、この変更で順序は変えない。順序を壊す故障を検出する GPU テストは作らない(レガシーの描画・マスク・リゾルブを組む大きなハーネスが要る)。
      c01 の遮蔽なしとの画の差で見る。
  - **計測**(c01・AA 無し・起動時から時間刻み固定・pool 512・既定の T と遮蔽): (a) HW だけ(既定)/ (b) hybrid・単相(旧)/ (c) hybrid・二相の ABBA 4 往復
    (GpuFrame は峰ごと・SW / HW のラスタ・カリングのパス)、主ビューのクラスタ / 三角形(HW / SW 別、相2 の復活)、遮蔽なしとの画の差、動くカメラ。
    (c) が (a) より速ければ、hybrid・二相を既定にする提案をユーザーへ上げる(条件 = テスト・RenderChecks 通過)。
  - **結果**(2026-10-15 実装。詳細は `MeshletCookQuality.md` §33):
    - 描画量: (c) の主ビューは (a) と同じ 31,077 クラスタ / 2.95M 三角形(うち SW 6,730 / 0.69M)。(b) は 39,895 / 3.82M。
    - GPU(ABBA 4 往復): GpuFrame の中央値 (a) 11.015 / (b) 11.002 / (c) 11.060 ms(run の範囲は重なる)。(c) は HW のラスタが 1.044 → 0.843 ms と減るが、
      SW 一式(ラスタ 0.101 + クリア 0.042 + 合成 0.047)が足されて互角。→ **既定化は提案しない**(既定は HW だけのまま。hybrid は opt-in)。
    - 画: 遮蔽なしとの差は (a) と同じ水準。動くカメラ 161 フレームで (c) は遮蔽なしの hybrid と(経路の始めへの瞬間移動の 1 フレームを除き)一致、(b) は 108 フレームで差。
    - テスト `MeshletHybridTwoPhaseTest.*`。わざと壊した 3 種(`hzb1` を合成の前から / 相2 の追記なし / 追記範囲の slotClass を書かない)で落ちることを確かめた。
      テストの場面の前提は「SW の壁の後ろの板の範囲の 98% 以上を SW 担当が描く」(格子の端のいびつなクラスタが HW になり 1 画素かかる場合がある)。
    - c01 で GBufferNode の順序の故障(`hzb1` の後に合成)を入れると主ビューが +3.7% のクラスタを描く(戻した)。
- **スキャンライン版**(2026-10-15。opt-in・**既定 0**。結果は `MeshletCookQuality.md` §34):
  - CVar `r.VisBuffer.SwRaster.Scanline`(主ビューの全 SW・hybrid)/ `r.Shadow.Meshlet.SwRaster.Scanline`(影)。別エントリ `CsVisBufferSwRasterScanline` /
    `CsShadowSwRasterScanline`(使わない側のループのレジスタを矩形版の PSO に載せない)。wave 詰め(WavePack)が立っていればそちらが優先(詰めた版は矩形版のまま)。
  - 手法(Karis 2021 の SW ラスタのスキャンライン版): wave の中に包む矩形の x 幅 5 画素以上の三角形があれば(`WaveActiveAnyTrue`。引数は uint の積で畳み、
    分岐を作らない = 上の DXC の罠)、その wave は行ごとに 3 辺の不等式から x の区間を解いて区間の画素だけを書く。それ以外の wave は矩形版。
  - 区間(`VisBufferRasterMath` の `SetupScanlineEdges` / `ScanlineRowSpan`): 辺関数を int32 で持つ(矩形の辺が 64 画素 = 24.8 で 16384 未満のときだけ。
    それ以上の三角形と near クリップの経路は矩形版)。端は `c / stepX` の float の見積もり(誤差 < 1)を整数の積で 1 段だけ補正する = **矩形版の判定
    (EdgeFixed + top-left のバイアス)と同じ画素の集合**。浮動小数の交点を共有辺で同じ演算列にそろえる形(Kenzel ら 2018 §5)は、この補正で交点の丸めが
    消えるので要らない。
  - 深度: 画素の書き込み(`WriteSwPixel` / `WriteShadowSwTexel`)を両版で共有し、補間の式を `precise` にした。fast-math のままだと DXC が
    `(Σ e·z)·invArea` へ並べ替え、和の順がループの形で変わって深度のビットが食い違った(DXIL で確認)。`precise` は矩形版の深度も ulp 単位で変えうる(SW は opt-in)。
  - 結果: VisBuffer・深度・影マップは矩形版とバイト一致(テスト)。c01 の SW ラスタのパスは閾値 16 で −9%・32 で −25%(8 は変わらず)。GpuFrame は
    主ビュー hybrid・閾値 16 + スキャンラインが HW だけより −0.04 ms(0.4%)で最良、影の SW はどの閾値でも HW だけより遅い → 既定は変えない。
  - 検証用カウンタ(テストだけ): `SetTestCountersForTests` / `SetSwTestCountersForTests` で、三角形を描いたループ {スキャンライン, 矩形} を数える(画は同じなので画では見えない)。
  - テスト: `VisBufferRasterMathCpuTest.ScanlineSpansMatchRectRule*`(CPU で出荷の関数。閉じたメッシュで二重塗り・穴 0、矩形版の判定と不一致 0)/
    `SwRasterScanlineTest.ClosedMeshesCoverEachPixelOnceAndMatchRectAndHw`(画素に正確に乗る正射影・三角形ごとに z を変えて z の順を反転した 2 回。
    C++ の神託・矩形版・HW と全画素一致)/ `SwRasterScanlineGbvTest.*`(GBV)/ `MeshletVisBufferTest.SwRasterScanlineMatchesPerClusterKernel`(hybrid・near クリップの経路)/
    `SwRasterWavePackMatchesOnCookedAssets`(スキャンライン版も)/ `ShadowSwRasterScanlineMatchesRectKernel` / `MeshletShadowSwRasterMatchesHw`(スキャンライン版も)。
  - わざと壊して落ちること: 端の補正を外す / 上端の丸めを floor → round / top-left のバイアスを無視 / 区間のループを 1 画素短く(主ビュー・影)/ wave の選択を常に矩形版。
- **外部の読み取り監査(hybrid の SW ラスタ)の確認**(2026-10-15。以下は試作前の既定経路の監査。試作・計測は後掲。QEM / DAG 側は `MeshletCookQuality.md` §35):
  LOD 投影・LOD0 固定・簡約器の境界誤差については、2026-10-16 の修正を同 §36 に記録する。以下の SW 方式比較と別の変更で、LOD 補正は描画量を増やす方向に働く。
  1. **事実**: 順序は HW(`GBufferNode.cpp` の `rasterize`)→ `VisBufferSwClear` → `VisBufferSwRaster` → `VisBufferSwMerge`、全部グラフィックスのキュー。
     SW のバッファはプールの使い回しで前フレームの最後が合成の `SrvPixel` = クリアの前にグローバルバリア SrvPixel → UavCompute
     (`RenderGraph.cpp` の `AddGlobalTransition`。PIXEL_SHADING を待つ)が出て、先行する HW のピクセル処理を待つ。Karis 2021 p.87 は HW も
     色・深度を持たず 64bit 原子書き込みで同じ UAV に書き、合成を省いて SW と非同期に重ねる構成。Zen で HW を UAV 書きにしても、後段(Hi-Z・レガシー
     描画・リゾルブ)が D32 / R32 を要るので展開処理は残る。HW/SW のラスタを重ねる場合も、両者の結果を読む展開はその完了後。
     Nanite 自身も p.102 で通常深度と HTILE を出力する。Anvil GDC 2026 p.52 の 0.24 ms は HW ラスタ部分の差(64bit UAV 590 μs → RT 350 μs)。
     SW→合成→HW は SW 深度を HW に渡す逐次実行。別キューへ移す案では、RenderGraph の読み取り同士にも張られる待ち(共有 visibleList / slotClass)を解決する必要がある。
  2. **事実**: クリア(`DispatchTiled2D` で全画素)と合成(全画面三角形・未書きは discard)は CPU の `slotClass.IsValid()` しか見ず、SW 担当 0 でも走る
     (`VisBufferSwRasterPass.cpp` の `AddMergePass` / `AddClearAndRasterPasses`)。案: カリングで SW クラスタが触るタイルの bit を立て(Anvil p.53–55)、
     クリアと合成をそのタイルへ限定する。削減幅は未計測で、SW の画素率に単純比例しない(安全側のクラスタ範囲でタイルへ印を付ける)。Anvil p.56 の clear+resolve は 186 → 124 μs。
  3. **事実**: 振り分けはクラスタの球の投影半径 < `r.VisBuffer.SwPixelThreshold`(既定 8 px。`MeshletCull.slang` の hybrid 分類)。Karis 2021 p.88 は
     「三角形の辺が 32 px 未満のクラスタ」= 三角形の大きさ。同じ半径でも三角形数で辺の長さが変わる。案: cook でクラスタの最大辺長を持ち、投影した辺長で分ける。
  4. **事実(既定の矩形版)/ 一部(スキャンライン版)**: 矩形版は画素ごとに `EdgeFixed` を 3 回(int64 の積 6。DXIL でも内側のループに残る)、深度は画素ごとに
     重心から(`WriteSwPixel`。`precise`)。スキャンライン版は区間の中の辺を int32 の加算で進めるが、深度は画素ごとの重心のまま。Karis 2021 p.86 は辺と深度を
     加算で更新。案: 矩形版も span < 64 px は int32 の増分に(面積の判定は既に int32 の経路あり)、深度は `z0 + dzdx·x` の増分に(深度のビットが変わる =
     スキャンラインとの一致の取り方を作り直す)。期待(推定): SW ラスタのパスの 1〜3 割。閾値 8 では SW ラスタ自体が 0.1 ms なので全体では小さい。
  5. **事実(訂正として正しい)**: パスの区間の開始タイムスタンプはバリアの前(`RenderGraph.cpp` の `ExecutePass`。「バリアのコストもパスに含めて計測する」)。
     ただし D3D12 の timestamp は先行処理完了時の BOP 採取。開始がバリア前という事実だけでは、§33 のクリア 0.04 ms に先行 HW の残り待ちが含まれるとは判断できない。

- **主ビューの部分タイル処理と SW 先行の比較経路**(2026-10-15):
  - `r.VisBuffer.SwRaster.PartialTiles=1`: hybrid(モード 2)の SW バッファのクリア・合成を、対象クラスタが触れる **32×32 画素**のタイルに限定する。
    既定 0 は従来の全面処理。タイル個数を固定する構成ではない。全 SW(モード 1)は従来の全面処理を使う。
  - 通常の compact/hybrid 経路では、既存の `MeshletInstanceCull` がタイル bitset を 0 初期化し、カリングの SW 分類時に印を付ける。
    頂点を再フェッチせず、クラスタのローカル境界球を包む箱の 8 隅を実インスタンス行列と**現在のラスタと同じジッタ込み VP**で投影する。
    非一様スケール・鏡映・せん断も実行列を使う。スキン・風・インポスタのフラグを持つ SW クラスタ、無効な境界球、
    near より手前・w<=0・非有限の投影隅を含む箱は安全側に全画面へ退避する。guard band はラスタと共通の `ProjectClip` の clamp を使い、
    別エントリの投影の丸め差に備えて画素矩形を 1 画素広げる。印は保守的で、最終的に書く画素より広くてよい。
  - 既存の `FinishCompaction`(flat の CompactScan / 階層の BitScan 共通)が、確定した SW 件数から `swTileArgs`(32 B: dispatch@0 / draw@16)を生成する。
    消費側はカリングの同じ RG ハンドルを使い、clear / merge の `IndirectArgs` 読みとタイル印の SRV 読みで依存を張る。
    通常経路の末端は SW clear → raster → merge で、タイル用の独立した準備パスは追加しない。箱の投影・印付け・引数生成の費用はカリング側の計測に含まれる。
    カリング済みの印を渡さない standalone 互換経路だけ、初稿の `VisBufferSwTileInit` + `VisBufferSwTileMark`(実頂点の追加変換)を使う。
    印はあるが SW 区画を持たない疎な経路では、印を保持したまま `VisBufferSwTileInit` で引数だけを生成する。
  - SW 区画のある経路では、GPU の SW 件数が 0 なら clear dispatch.x / merge instanceCount も 0。
    通常の compact 経路では bitset 初期化も既存 InstanceCull 内で済む。SW 区画なしの互換経路は印で画素処理を省くが、起動自体は容量に基づく。
    `VisBufferSwClear` は対象タイルの画素だけを初期化し、`VisBufferSwMerge` は非対象タイルの三角形を VS で退化させる。
    部分化してもラスタ本体・深度計算・マージの PS は同じ。処理対象タイルは毎回先にクリアするため、前フレームの未使用領域を読む必要がない。
  - `r.VisBuffer.SwRaster.SwFirst=1`: hybrid を SW → 合成 → HW の順にする。既定 0 は HW → SW → 合成。
    SW 先行では最終 RT / DS を先に確保し、合成の Clear_Store で背景まで初期化し、HW は Load_Store で追記する。
    SW が 0 件でも RT / DS のクリアは行う。分類バッファのない経路では従来の HW 初期化へ戻る。
    深度比較は Greater のままなので、完全に同値の HW/SW 面では先行側の payload を保持する(順序間の完全一致は契約にしない)。
  - 両設定とも比較用・既定 0。カリングと HW/SW の処理は同じ Graphics キュー上で順次実行し、非同期に重ねない。
    二相遮蔽の相 1 は HW/SW の合成を終えてから Hi-Z を作り、相 2 は HW 追記を維持する(相 1 のタイル印・引数を再初期化しない)。
    LOD・簡約・描画対象の分類基準は変えない。`sw-raster-tiles` RenderCheck が各順序の全面 / 部分処理を比較する。

- **初回試作(独立の頂点マークパスあり)の計測結果**(2026-10-15): 以下は改善前の記録。**既定 OFF を維持**。
  - RTX 3070 / driver 576.02 / Profile、VeniceAll、実寸 **1280×720**。LOD 誤差 0.8 px、SW 球半径閾値 8 px、矩形カーネル、WavePack OFF、
    主ビューの二相遮蔽 ON、影の SW OFF。同じプロセスで 5 条件を往復 2 回(各条件 4 区間)。各区間は切替後 100 フレームを捨て、
    100 フレーム平均 2 本と RG 9 標本を採る。合計 GPU 平均 40 本 / RG 180 標本。GPU フレーム列は区間内平均 2 本の中央値をさらに 4 区間で集計。
    パス列も区間ごとに合計してから中央値を取り、単純な個別中央値の足し算ではない。単一 GPU / 単一シーンの結果。

    | 条件 | GPU フレーム (ms) | 主ビュー HW+SW ラスタ関連合計 (ms) | SW 全パス (ms) |
    |---|---:|---:|---:|
    | 全 HW | 8.7960 | 0.8007 | 0 |
    | 従来 hybrid / 全面 / HW 先行 | 8.7948 | 0.8208 | 0.1440 |
    | 部分 / HW 先行 | 9.0183 | 1.0358 | 0.3605 |
    | 全面 / SW 先行 | 8.7873 | 0.8182 | 0.1455 |
    | 部分 / SW 先行 | 9.0010 | 1.0311 | 0.3595 |

  - HW 先行同士の clear+merge は **0.0435 → 0.0256 ms** と減ったが、TileInit+TileMark が **0.2350 ms** 増えた。
    SW ラスタ自体は約 0.100 ms。準備費用を含めると約 0.2165 ms 増え、GPU フレームも約 0.2235 ms 悪化した。
    全面処理での SW 先行の差は約 -0.0075 ms、各区間のばらつきと比べ小さいため明確な優位とは判定しない。
    全 HW と従来 hybrid のフレームもほぼ互角。この結果は追加の頂点変換パスを持つ**この試作**の評価で、Anvil の部分処理一般の否定ではない。
  - この結果を受け、別頂点パスを廃止してカリングへ統合した(現在の契約は前掲、再計測は後掲)。
    永続 SW バッファと前回 dirty tile の管理は未実装。初回・リサイズ・ビュー再使用・GPU 実行中フレームの寿命設計が必要。
    キューの非同期化は行っていない。
  - 証拠: `Saved/SwPartialExperiment/inprocess_threshold8_scanline0/{plan,result}.json` と `run.log`、RG 180 ファイル。
    初回の別プロセス 20 回比較は解像度要求 1920×1080 を満たさなかったため不採用(`--embedded` では `r.SetRes` が窓へ適用されない)。
    影と HW ラスタに起動ごとの大きな揺れもあった。既存の約 0.09 ms と今回の 0.0435 ms は同条件の比較として扱わない。
  - 正しさ: Profile の関連 94 件と、重なり/Scanline/WavePack の条件を強化した追加 3 件の Debug 実行(GBV を含む)は通過。
    Debug の既存 `gpu-validation` RenderCheck も通過。ただし新規 `sw-raster-tiles` は **FAIL**: 同順序の全面/部分で Sponza の Lit が
    633 画素(0.0687%、最大 4/255)違う。閾値や警告許可は緩めていない。診断では Depth / Meshlet / SSAO / Lit+SSAO無効は一致したが、
    BaseColor 1,981 画素・Normal 2,003 画素に差がある。BaseColor の差は線形 UNORM8 の最小 1 段と整合するが原因は未確定。
    PNG の Depth/Meshlet 一致は生の float depth / triangle payload 一致を証明しない。この未解決差もあるため出荷可能な変更とは判定しない。
    証拠は `Saved/RenderCheck/20261015-212727/sw-raster-tiles/report.json` と `Saved/SwPartialExperiment/DiagnosticImages/`。
  - 移動時の検証は VeniceAll / 二相遮蔽 ON / 1280×720、カメラ回転 21 枚＋並進 21 枚を各条件で撮影。
    露出補正 +3 の最終撮影 210 枚は非黒率 58〜69% で成立し、同順序の全面/部分 2 ペアと従来 hybrid の再実行 1 ペア、
    計 **3×42 枚が RGBA 完全一致**。保存ログ・画像寸法・同一バイナリも照合した。`Saved/SwPartialExperiment/movement_bright/analysis-movement-1280/summary.json`。
    暗すぎた旧撮影と、時刻が異なり従来経路の反復から差の出る同一プロセス撮影は画像合格の根拠にしていない。
  - ビルドは Debug / Profile とも成功。全作業ツリーの presubmit は既存 `tmp/` 監査生成物の絶対パスで失敗したため別記とし、
    今回の製品・テスト・設計書 10 ファイルは既存規則で限定検査して違反 0・抑止 0。検査規則は変更していない。

- **カリング統合版の再計測**(2026-10-15): 独立の TileMark と TileInit を除去した。既定は引き続き OFF。
  - 同じ RTX 3070 / Profile / VeniceAll / 実寸 1280×720 / 二相遮蔽 ON。しきい値 8 と 16 をそれぞれ同一プロセスで
    5 条件×4 区間、GPU 100 フレーム平均 40 本と RG 180 標本で測定。両測定の exe SHA は同じ。
    全標本で独立 TileInit / TileMark / 診断 RawCopy が存在しないことを確認した。カリングへ移った仕事を隠さないため、
    以下の「関連合計」は各標本の主ラスタと主カリング(相 1/2、影・Multi・Stats を除く)を足してから集計する。

    | SW 半径しきい値 | HW 先行の全面→部分 | 全面 (ms) | 部分 (ms) |
    |---|---|---:|---:|
    | 8 px | clear + merge | 0.04300 | 0.02450 |
    | 8 px | SW 全パス | 0.14390 | 0.12335 |
    | 8 px | 主ラスタ + 主カリング | 1.46330 | 1.44945 |
    | 8 px | GPU フレーム | 8.74950 | 8.76800 |
    | 16 px | clear + merge | 0.04560 | 0.03490 |
    | 16 px | SW 全パス | 0.25040 | 0.23920 |
    | 16 px | 主ラスタ + 主カリング | 1.44390 | 1.44235 |
    | 16 px | GPU フレーム | 8.74850 | 8.75000 |

  - 8 px の clear + merge は約 43% 減り、カリング増分込みの関連合計も往復 2 round で **13.50 / 14.30 µs** 減った。
    ただし GPU フレーム差は **+19.50 / −17.25 µs** と符号が逆で、全体の優位は未実証。
    16 px は clear + merge の削減が小さく、カリング増分も大きいため、関連合計の削減は **2.15 / 3.10 µs** に留まる。
    16 px の GPU フレーム差も **+5.25 / −10.25 µs** と安定しない。しきい値を大きくすれば得になるという結果ではない。
  - SW 先行の全面→部分も関連合計は減る(8 px で 12.80 / 13.90 µs、16 px で 3.90 / 4.50 µs)。
    これは同じ順序内での部分化の比較。SW 先行そのものの優位や、HW と SW の同時実行を証明しない。
  - 証拠: `Saved/SwPartialExperiment/inprocess_integrated_threshold8/`、`inprocess_integrated_threshold16/`、
    `main_cull_integrated_8_16.json`。途中の「カリングマーク + 独立 TileInit」版は `inprocess_cull_threshold8/` と
    `inprocess_cull_threshold16/` に別保存した。初回試作との別起動の絶対時間差は高速化量に使わない。
  - 解像度の制限: embedded 起動は `r.SetRes` を適用せず、親エディタからリサイズされない場合は窓の既定 1280×720。
    今回は実寸を RG と PNG で確認した。1920×1080 の結果とは扱わず、過去に言及された 0.09 ms と直接比較しない。
  - **非同期化の実装上の障害**: `RenderGraph.cpp` の buffer アクセス処理は read 同士でも queue が違えば直前 batch に待ちを張り、
    reader も `lastBatchIndex` を更新する。したがって Cull(Graphics)→SW(Compute)→HW(Graphics) と登録するだけでは、
    共通の visibleList / slotClass 読みが SW→HW の待ちを作る。単純な AsyncComputeScope 追加では重ならない(コード監査、今回動的試作なし)。
    共有 reader の追跡と次の writer/alias への待ちを含めた RG の設計変更、または SW 用コピーの費用比較が必要。
    Read 宣言の削除や同一資源の二重 Import で待ちを消す方法は正しくない。
    SW が直接参照する skin / wind 等の外部入力も、現在は先行 Graphics producer と cull の順序に依存するため、
    静的メッシュだけの検証を全入力の同期保証に拡張しない。

- **実景の色差の追加切り分け**(2026-10-15): 部分処理 OFF の同じ設定でも 633 画素の差が再現し、ResolveAsync=0 でも消えなかった。
  - カリング統合版の `sw-raster-tiles` は同じ partialSwFirst の再撮影が不一致で INVALID。
    同期リゾルブ診断も fullHwFirst の再撮影が不一致で INVALID。比較基準・警告許可は変更していない。
    証拠: `Saved/RenderCheck/20261015-221000/sw-raster-tiles/`、`Saved/SwPartialExperiment/SyncDiagnosticCull/`。
  - `r.VisBuffer.DumpRaw <識別名>` を診断用に追加した(既定空/0で無効)。次の Lit 主ビューの GBuffer 解決後・decal 前で、
    payload / depth / BaseColor / Normal / visibleList / counters を readback し、GPU 完了後に
    `ProjectSaved/VisBufferRaw/` の新規フォルダへ行のパディングを除いて保存する。既存結果を上書きしない。
    時刻・device/view frame・行列・CVar・形式は metadata に保存する。名前は英数字・`_`・`-` の 80 字以内。
    複数ビューの device frame は共通。pending 保存中や対象なしはエラー、終了前に消費できなければ警告を残す。
    コピーは Graphics で async を待つため、診断自体が順序・資源寿命を変える点を明記する。
  - `raw_integrated_sync` の 6 起動で PNG の 2 群を再現。同じ全面/HW 先行の `00` と `02` は、時刻・行列・設定、
    **生 payload・復号 ID・float depth がバイト一致**した一方、BaseColor 2,177 画素(RGB 最大 1 段、alpha 一致)、
    Normal 16,999 画素、最終 PNG 633 画素(最大 4/255)が異なった。全て描画面上の差。
    Normal の八面体復号後の角度差は中央値 0.0283° / 95% 点 0.131° / 最大 0.663°。
    符号化値の最大差約 0.982 は継ぎ目なので、大きな法線破綻と読み替えない。
  - この対では差の発生を可視性決定以後へ絞れたが、材質・頂点入力の一致は未確認で、原因確定や修正済みとはしない。
    別起動では instance 登録順も変わり得るため、復号 ID の相違だけを幾何の相違と解釈しない。
    visibleList の未使用末尾も比較しない。DebugView は上流の RG パスを cull するため、別表示の Depth PNG 一致はこの証拠の代わりにならない。
    証拠: `Saved/SwPartialExperiment/raw_integrated_sync/comparison.json` と各起動の raw/PNG/metadata/ログ。
  - 同じ条件の RG 付き追撮 2 起動(`raw_integrated_sync_rg/`)でも同じ色差を再現し、両方で
    GBufferLegacy / VisBufferResolveCaptureDepth / VisBufferResolveMarkLegacy がなく、VisBufferRawCopy が存在した。
    この条件の legacy 合成経路は除外できる。追撮対の ID は登録順が異なるため一致とは扱わない。
    RG の JSON 形式は実フレーム番号を出さないので、要求 tick=329、raw の viewFrame=329/device frame=330 と分けて記録した。

- **カリング統合版の検証**: Debug / Profile ビルド成功、Profile の関連 96 件、追加/拡張 5 件の Debug 実行(GBV を含む)が成功。
  既存 `gpu-validation` RenderCheck も Debug で PASS(333.7 秒、`Saved/RenderCheck/20261015-223306/gpu-validation/report.json`)。
  VeniceAll / 二相遮蔽 ON / 実寸 1280×720 の回転21＋並進21フレーム×5起動、210枚も再撮影し、
  同順序の全面/部分と全面の再実行の **3ペア×42枚が RGBA 完全一致**した。
  証拠: `Saved/SwPartialExperiment/movement_integrated/analysis-movement-1280/summary.json`。
  最終版の `sw-raster-tiles` 再実行も、部分処理 OFF の fullHwFirst 再撮影が約0.069%不一致で INVALID
  (`Saved/RenderCheck/20261015-224308/sw-raster-tiles/report.json`)。この失敗を合格へ読み替えない。
  ただし上述の実景の完全一致検査は未合格なので、出荷可能とする判断や既定値の変更は行わない。

- **LOD 投影補正後の再計測**(2026-10-16。`MeshletCookQuality.md` §36): VeniceAll c01、Profile / RTX 3070、1280×720、AA なし、
  T=0.8、全ページ常駐、影 HW、閾値 8、スキャンライン 0。描画量の統計は無効。同一プロセスで 5 設定を往復 2 回(20 区間)、
  各切替後 100 tick を捨てて 200 tick を観測、40 GPU 窓 / 180 RG。独立した TileInit / TileMark パスは全標本で 0。
  §36 の修正前後比較は `stats.Meshlet=100` のため、そちらの約 9 ms と下表を直接比較しない。

  | 方式 | GPU 中央値[区間の範囲] ms | clear + merge ms | 主ラスタ + カリング ms |
  |---|---:|---:|---:|
  | HW | 7.8625 [7.8525–7.9185] | 0 | 1.41425 |
  | 全面・HW 先行 | 7.8643 [7.8270–7.9355] | 0.04360 | 1.40455 |
  | 部分・HW 先行 | 7.8230 [7.8020–7.8680] | 0.02560 | 1.39115 |
  | 全面・SW 先行 | 7.8498 [7.7960–7.8870] | 0.04560 | 1.39890 |
  | 部分・SW 先行 | 7.8448 [7.7825–7.8580] | 0.03020 | 1.38915 |

  - 全面 → 部分(HW 先行)で clear + merge は約 18 μs 減った。カリングへ移した印付けを含む主ラスタ + カリングも、
    往復の各ラウンドで 12.30 / 16.00 μs 短縮した。SW 先行の全面 → 部分でも 9.75 / 9.65 μs 短縮。
  - 部分処理同士で HW 先行 → SW 先行は主ラスタ + カリングが −3.05 / +3.55 μs と符号反転、GPU は +1.75 / +5.25 μs。
    **部分処理の局所的な改善は再現したが、SW 先行の優位は確認できない**。GPU 全体には各方式内でも 66〜109 μs の区間変動があり、
    表の全体差をそのまま因果的な短縮量とはしない。全て Graphics のままで、真の HW/SW 並走や共有 64bit UAV の比較ではない。
  - 引用された「固定費と順序が得を食った」は、固定費の寄与はこの削減で支持される。順序が主因という部分は未確定。
    共通 UAV 方式で残る深度展開は、HW と SW の結果を使う以上、両ラスタの完了後になる。重ねる候補は HW と SW のラスタ処理。
    現在の Zen では部分処理を先に評価する根拠があり、Nanite の方式と Anvil の方式の普遍的な優劣を示す比較ではない。
  - 結果: `Saved/MeshletCorrectness/sw-after/{result,main_cull_analysis}.json`。描画の修正後検証は `MeshletCookQuality.md` §36.1。
    過去に確認した `sw-raster-tiles` の同一設定再撮影の不一致は別途未解決で、今回の性能結果で解消扱いにしない。既定値は変更しない。

### 2-1-m. SSR の denoiser と分類(FidelityFX SSSR 型。2026-11-09。opt-in・既定 Off)
- 目的: 確率的 SSR の後段(§2-1-j の Resolve 9 タップ + 0.9 蓄積のテンポラル)は静止でも水面に斑点が残り(c01 運河で 5 フレーム差の
  水面 mean|Δ| 5.7 / 8 超 19.6%)、UE の SSR / AAA の反射 denoiser に見劣りする。AMD FidelityFX SDK v1.1.4(MIT)の反射 denoiser と
  classify_tiles の構成を Slang へ移し、トレース(VNDF + Hi-Z・§2-1-j)は Zen のまま使う。`r.SSR.Denoiser 1` で切り替え(既定 0)。
- 構成(`Passes/SsrDenoise.slang`。`// @thirdparty Begin/End - FidelityFX-SDK` + `Passes/FidelityFX-SDK.tps`):
  1. **Reproject**: 履歴の再投影先を 2 候補から選ぶ(反射面の再投影 = velocity / カメラ、交点の視差の再投影 = 面の距離 + レイ長だけ視線を伸ばした点。
     法線・粗さが局所と合えば後者)。ディスオクルージョン(法線 1.4・深度 1.0 の指数重み・閾値 0.9)が低ければ周囲 1 画素 → 2×2 の重み付け。
     {分散, 標本数}(RG16F)を更新し(標本数の上限 = `r.SSR.Denoiser.MaxSamples` 32 × (1 − e^(−100 r))・下限 8)、8×8 の平均放射輝度を縮約で作る。
  2. **Prefilter**: 15 タップ(Halton(2,3) を [−3, 3])の空間フィルタ。重み = 法線^512 × 深度 × 放射輝度(平均との差・分散) × 分散の係数。
  3. **ResolveTemporal**: 9×9 ガウスの局所統計で履歴を箱クリップ(幅 = (σ + |平均 − 8×8 平均|) × `r.SSR.Denoiser.TemporalStability` 0.7 × 1.4)、
     標本数 1/N で蓄積。次フレームの履歴 {法線, 粗さ}(RGBA16F)と深度(R32F)も書く(FFX はアプリが前フレームの G-Buffer を渡す。Zen は
     `ViewportHistory` の `ssrMomentsHistory / ssrSurfaceHistory / ssrDepthHistory` で持つ)。出力の信頼度に §2-1-j と同じ粗さのフェードを掛ける。
  定数は `ffx_denoiser_reflections_config.h` の値そのまま。
- **Zen で変えた点(ミス = 標本なし)**: FFX はミスを環境マップで埋めるので全画素に放射輝度があるが、Zen のミスは {0, 信頼度 0}
  (合成でプローブ / 空へ落ちる層構造)。そのまま移すと平均・空間フィルタ・箱クリップが黒へ寄り、SSR 項の壁の明るさが半分以下になった
  (c01 運河・上半分の平均 36 → 16)。平均と空間フィルタは**信頼度を重みに掛け**、テンポラルは**信頼度で前乗算して混ぜる**
  (`MixByConfidence`。色は当たった標本だけの平均、信頼度 = 近傍の被覆率として別に蓄積)。今フレームがミスなら分散は履歴の値を引き継ぐ。
- **分類**(`CsSsrClassify` の `denoiserClassify`。FFX の classify_tiles): 従来の「同じ平面なら共有」ではなく、2×2 の中で
  `r.SSR.Denoiser.SamplesPerQuad`(1 / 2 / 4。既定 1 = 左上)の位置だけ飛ばして残りはコピー(平面の判定なし。縁の違いは denoiser の
  法線 / 深度の重みが受け持つ)。鏡面(粗さ < 0.0001)は常に自分の 1 本。**前フレームの分散**が `r.SSR.Denoiser.VarianceThreshold`(既定 0)
  より大きい画素は共有せず自分の 1 本(variance-guided。負で無効)。レイの 1 語は x(16 bit)| y(13 bit)| コピー先(3 bit: 横 / 縦 / 対角)。
  同時に **denoiser のタイル(8×8 画素)の旗(R8_Uint)と一覧**を作り、Reproject / Prefilter はタイル一覧の `DispatchIndirect` で回る
  (ResolveTemporal は履歴を全域に書くので全画素。旗 0 のタイルは term 0)。対象外のタイルは 1・2 が書かないので、読み側
  (`LoadRadiance` / `LoadNeighborhood` / 8×8 平均の双線形)は旗を見て 0 にする。
- 実測(c01 運河 `c01_canal_ew`・1080p・Profile・r.AA 0・ABBA × 2・統計なし。従来 → denoiser):
  - 全画面版(分類の移植前): SSR 合計 1.33 → 1.87ms(Reproject 0.37・Prefilter 0.21・ResolveTemporal 0.24 が Resolve 0.18 + Temporal 0.10 に代わる)。
  - 分類 + タイル版・`VarianceThreshold 0`: 1.33 → 2.02ms。分散 > 0 の画素がほぼ全部で Trace 0.92 → 0.85 しか減らず(テストの床でも
    4,096 → 11,850 / 16,384)、タイルは壁(粗さ ≤ 0.6)で画面のほぼ全部が対象になるので省けない。
  - 同・`VarianceThreshold 0.02`(0.1・無効でも同じ): **1.33 → 1.59ms(+0.27)**。Trace 0.92 → 0.455(2×2 に 1 本)、
    denoiser 3 パス 0.39 + 0.27 + 0.35 = 1.01 が Resolve 0.18 + Temporal 0.10 に代わる。denoiser の 1ms は 1080p のほぼ全画素で
    9×9 の近傍統計 × 2 と 15 タップを回す分で、参照実装と同じ構成の費用。差が出るのは反射面が画面の一部の場面(タイルで省ける)。
  - 画(0.02。0 と同じ): 静止 5 フレーム差の水面 mean|Δ| 5.7 → 3.1(8 超 19.6% → 6.3%)、カメラ移動中(3 cm/フレーム)の水面の局所 σ
    6.0 → 4.8・残像なし。最終色の差は水面に限られ(mean|Δ| 3.3・32 超 1.2%)、壁は同じ。水面の映り込みは斑点が消える一方で
    高周波のさざ波の細部が従来より柔らかい(2×2 に 1 本でも全画素と見分けがつかない)。
  - 既定は従来のまま(2026-11-09)。+0.27ms と細部の柔らかさを取るかはユーザーの判断。
- テスト: `SsrPassTest.DenoiserMirrorFloorReflectsWallFromPreviousFrameColor`(鏡面は denoiser を素通りして従来と同じ色)/
  `OutputsAreFiniteNonNegativeAndConfidenceInRange` の denoiser 3 件 / `DenoiserClassifyTracesOneRayPerQuadPlusVarianceGuidedRays`
  (粗い床で 2×2 に 1 本 = 全画素の 1/5〜3/10、分散の追加で増える、鏡面は全画素)。

### 2-1-n. SSR のトレースが UE の 10 倍の調査(2026-11-09)
- 事実(c01 運河・1080p・AA なし・RTX 3070・最大粗さ 0.6): UE 5.8 の SSR(`r.ReflectionMethod 2`。品質は PostProcessVolume の
  ScreenSpaceReflectionQuality で決まり `r.SSR.Quality` は上限)は、品質 2(プロジェクト既定・1 ray/px・**glossy なし** = 粗さを使わない)で
  RayMarch **0.09ms**、**品質 3(粗さを使う glossy・4 ray/px)で 0.33ms**、品質 4(12 ray/px)で 0.95ms。UE は AA なしだと水面がディザの斑
  (後段は TAA 任せ。SSR 用の denoiser は既定 0)。Zen の Trace は glossy 1 ray/px(粗い面は 2×2 で 1 本)で 0.92ms(当時の既定)。
  Lumen Reflections は 1.9ms。**処理内容が揃うのは品質 3**(品質 2 は glossy を計算しないので、軽量設定の目標値としてだけ使う)。
  レイ 1 本あたりでは Zen が 1 桁重いが、UE は歩数固定の近似マーチで Zen は厚み判定つきの厳密 Hi-Z なので「実装効率の差」とは言い切れない。
  反射対象の画素数・発射レイ数・ぼけ方は未統一(UE 側のレイ数は RayPerPixel × 反射画素数で、反射画素数は未計測)。
- 切り分け(`r.SSR.Debug.TraceAblation` = 時間の内訳を測る旗の和。画は壊れる。`E:/Temp/tb/a118/`):
  | 変更 | Trace | 反復 / 上限 64 | ヒット率 |
  |---|---|---|---|
  | 既定 | 0.94 | 37.8 | 49% |
  | 1 = 走査せず全部ミス(レイの準備 + 書きの固定費) | 0.08 | — | — |
  | 4 = ヒット後の交点色 / 法線を省く | 0.82 | — | — |
  | 2 = mip0 で潜在ヒットなら即ヒット | 0.48 | 12.6 | 85% |
  | 8 = mip を上げない | 0.81 | 54.0 | 20% |
  | 32 = 面の裏へ厚み以上に入ったら打ち切り | 0.72 | 29.7 | 46% |
  | 64 = 実深度判定をセル単位 1 回に | 0.84 | 37.4 | 50% |
  | `r.SSR.MaxSteps` 8 / 16 / 32 / 128 | 0.19 / 0.28 / 0.50 / 1.51 | — | — |
  反復数は旗 16(SSR 項へ r = 反復 / 上限・b = ヒットを書き、viewmode 27 を読む)。
- **観察**(原因の断定ではない): 時間 ≈ 反復数 × 反復 1 回の重さ。(1) レイ 1 本が平均 38 反復で、歩数の上限に比例して時間が伸びる
  (8 → 128 でほぼ線形)。(2) 半分のレイは 38 反復の末にミス(反復数の画で壁 = 粗い面が上限に張り付く)。(3) 反復 1 回に セル出口 t の
  計算 ×2 と mip の昇降(子セルの確認のための前進しない反復。FFX SSSR も `current_mip += skipped ? 1 : -1` の 1 段ずつ)。
  固定費(0.08)は UE 品質 2 の RayMarch 全体と同じ。VNDF(−0.05)・2×2 共有(無しで +0.35)は主因でない。
  mip の往復を全部消せても反復 64 → 42 で 1.5 倍にしかならず、UE との差はそれだけでは説明できない(wave の待ち・メモリの要因は未計測)。
- 歩数を減らすのは不可: 16 歩で水面の映り込みが消える(SSR 項の非ゼロ 43 → 14%・lit で 16% の画素が変わる)。旗 2 の近似も縞が出る(水面 59 → 34)。
  旗 32(裏へ入ったら打ち切り)は画がほぼ同じ(lit mean|Δ| 0.6・32 超 0.2%)で −0.22ms → **`r.SSR.StopBehind`(既定 1)として採用**(2026-11-09)。
  `HiZTraceParams::stopBehind`。面の裏へ厚み(`r.SSR.Thickness`)以上に入ったレイはそこでミス(合成はプローブ / 空へ)。薄い遮蔽物の
  背後へ抜ける従来の挙動は 0 で戻せる。水面の走査(`WaterTraceHiZ`)は従来のまま(別に判断する)。採用時の実測は下の追記。
- **② 粗い面の走査を粗く(採用・`r.SSR.RoughTraceRoughness` 既定 0.5)**: 粗さがこれ以上のレイは歩数の上限を半分(下限 8)、mip0 の実深度判定を
  Hi-Z のセル(半解像度)単位 1 回にして外れたらセルごと進む(`HiZTraceParams::coarseFine`。交点が 1〜2 テクセルずれても resolve / denoiser が均す)。
  しきい値の掃引(① の上・c01・1 回計測。lit の差は全部 mean|Δ| ≤ 0.3・32 超 ≤ 0.07%):
  | しきい値 | Trace | SSR 項 壁の平均(① = 34.4) | SSR 項 非ゼロ(① = 41.8%) |
  |---|---|---|---|
  | 無効 | 0.71 | 34.4 | 41.8% |
  | 0.5 | 0.69 | 31.7 | 40.8% |
  | 0.4 | 0.65 | 23.6 | 37.9% |
  | 0.3 | 0.62 | 20.5 | 36.3% |
  0.3 は映り込みの形がまだ分かる帯(GGX α = 0.09)まで粗くして壁の映り込みが 4 割減る(最終画には粗さのフェードで出ないが、プローブへ
  落ちる分が増える)。既定は壁の項をほぼ保つ 0.5(−0.03ms)。時間を取るなら 0.4。> 1 で無効(従来)。
- **③ 這うレイの早期打ち切りは効かなかった(外した)**: 「mip0 で潜在ヒットなのに当たらない反復が N 回続いたら打ち切る」を連続(8 / 16 / 4)と
  累積(旗 128)で試したが、① の上では Trace 0.72 → 0.73 / 0.74 / 0.69 で差なし(反復も 29.6 → 29.4)。① で裏へ入ったレイを切った後に残る
  壁の 22 反復は、mip0 の判定ではなく Hi-Z の「スキップで 1 段上がる → 潜在ヒットで 1 段下がる」の往復(前進しない反復)に消えている。
  次に効くのはこの往復を減らす設計(1 反復で複数段の昇降、または粗い面は Hi-Z を使わず歩幅固定の近似マーチ)。
- ① + ②(0.3)の合計(ABBA ×2・c01): SSR 合計 1.26 → 1.02ms。既定の 0.5 では ① とほぼ同じ 1.11ms(ABBA)。
- **②+④(少ないレイ + denoiser)の組**(ABBA ×2・既定 ①+② 0.5 対 `r.SSR.Denoiser 1; VarianceThreshold 0.02`): SSR 合計 **1.11 → 1.48ms(+0.37)**。
  Trace は 0.71 → 0.34 だが denoiser 3 パス 1.01 が Resolve + Temporal 0.27 に代わる。画は水面の映り込みが増えて滑らか(SSR 項 水面 56 → 69・
  非ゼロ 40.8 → 44.7%)。「−0.46 + 0.27」の見積もりは、+0.27 が既にトレース削減込みの正味だったので二重に数えていた。
- **走査の終わり方の内訳**(旗 32 / 128 / 256・既定・c01。SSR 画素に対する割合):
  | 領域 | 画面外 | 歩数上限 | 面の裏(①) | ヒット | うち背面で棄却 | 使えたヒット |
  |---|---|---|---|---|---|---|
  | 全体 | 24.5% | 7.9% | 19.9% | 47.7% | 15.4% | 32% |
  | 壁(上半分) | 23.0% | 8.0% | 38.6% | 30.4% | 27.0% | **3.4%** |
  | 水面(下半分) | 25.3% | 7.8% | 9.0% | 57.9% | 7.8% | 50% |
  前フレーム色が取れないヒットは 0%。**粗い壁のレイは 97% が無駄**(背後へ抜ける・背面に当たる = 面すれすれの自己ヒットが疑わしい)。
  水面は半分が使える。歩数上限に達するのは 8% で、予算を増やしても得は小さい。
- **領域ごとの走査費用**(診断: 旗 512 / 2048 で壁 = |N.y| < 0.5 / 床・水面のレイを一覧生成で除く。wave の組み合わせが変わるので目安):
  Trace 0.71 → 壁を除くと 0.50(−0.21・30%)、床・水面を除くと 0.25(−0.46・65%)。**時間の 2/3 は水面で、壁は 1/3**。
  「残る差の大半が壁」は撤回。壁は使えるヒット 3% に 0.21ms を使っているので、壁向けの省略は最大 0.2ms の価値。
- **背面棄却(壁の 27%)の切り分け**(旗 1024 / 4096。SSR 画素に対する割合):
  | | 壁 | 水面 |
  |---|---|---|
  | 背面で棄却 | 27.0% | 7.8% |
  | うち 幾何法線(深度から復元)なら表 = 法線マップ由来 | 2.5% | 0.6% |
  | うち 交点までの画面距離 < 4 px | 19.1% | 5.7% |
  | 発射方向が発射元の幾何法線の下(発射は法線マップ込みの法線で判定) | 5.8% | 1.9% |
  | 背面棄却 かつ 発射方向が幾何法線の下 | 0.8% | 0.3% |
  法線マップのせいでも発射方向のせいでもなく、**壁の棄却の 7 割は発射元から 4 px 以内で、背後から別の面に当たっている**
  (ray·normal > 0 = 手前の面の裏側から出てくる形)。壁の画素は窓の奥行き・手すり・庇が近接していて、発射直後に自分より手前の面の裏へ入り、
  厚み(0.5 m)の中なら「ヒット」になって背面で捨てられる。棄却の判定自体は正しく、捨てるのが妥当なレイ。厚みを小さくすればこれらは
  「面の裏」(①)で早く止まるが、どちらでもミス。原因は幾何の近接で、符号や座標系の誤りではない(未確認: 4 px 以内の内訳を個別のサンプルでは見ていない)。
- **画面外到達後の無駄**(2026-11-09): Zen の走査は `t < tMax`(画面外へ出る t)でループを抜け、FFX 版も位置が [0,1] を出た時点で止める。
  画面外で終わるレイ(全レイの 24%)の平均反復は Zen 25.4 / FFX 24.0 で差はなく、到達後に深度読み出しや mip の昇降は続いていない。この項目は終了。
- **Zen と FFX SSSR の走査カーネルの A/B**(`r.SSR.TraceKernel` 0 / 1。FFX SDK v1.1.4 `ffx_sssr_intersect.h` の InitialAdvanceRay / AdvanceRay /
  HierarchicalRaymarch を `HiZTrace.slang` の `TraceHiZFfx` へ移植。@thirdparty + `ZnShaders/Shading/FidelityFX-SDK.tps`):
  - 揃えたもの: レイ一覧・発射元・方向・乱数(同じ TraceRay)、深度ピラミッド(Zen の Max Hi-Z。FFX の mip 0 = フル解像度の深度、mip k = Hi-Z の
    mip k−1)、探索範囲(同じ origin / direction / 画面外クリップ)、最大反復 64、最詳細 mip 0、鏡面(粗さ ≤ 0.02 は残存打ち切りの対象外)、
    残存打ち切り 4、厚み・背面・画面端・交点色・resolve・temporal(全部 Zen のもの)。
  - 揃えられない条件: FFX は面を跨いだ所で止まる(validate で厚みの外なら棄却)= Zen の「裏へ入ったら打ち切り」(StopBehind 1)に近いが、
    Zen は「面の手前にいる偽陽性」ではテクセル単位に進み、FFX はセル境界まで進む。FFX の mip 上限 6 は Zen の全段に合わせた。
    ②(粗い面の歩数半分・セル単位判定)は Zen 側だけの機能なので、条件統一の計測では両方で切った(`r.SSR.RoughTraceRoughness 2`)。
  - 時間(ABBA ×2・診断なし・c01・1080p。SSR 合計): 既定(② 0.5・残存 4)Zen 1.035 → FFX 0.955(−0.08)/ 条件統一(② なし・残存 4)
    1.070 → 0.982(−0.09)/ 条件統一・残存 0: 1.162 → 1.070(−0.09)。Trace では約 −0.09ms(13%)。
  - 統計(条件統一・残存 4。SSR 画素 1,194,121 = 57.6%・**実発射レイ 882,541**(壁 196k / 床・水面 686k)は両方同じ):
    | | Zen | FFX |
    |---|---|---|
    | 平均反復 / 深度読み出し(1 レイ) | 29.0 / 31.5 | 29.3 / 30.0 |
    | ヒット(全部)/ うち背面棄却 → 使えるヒット | 42.5% / 15.4% → 27.1% | 45.2% / 17.7% → 27.5% |
    | 画面外 / 歩数上限 / 面の裏(厚みの外)/ wave 残存 | 23.9 / 3.3 / 18.7 / 6.9% | 18.7 / 2.8 / 22.1 / 6.6% |
    反復数・読み出し回数は同じ。FFX は「画面外」が 5pt 減って「面の裏」が 3pt 増える = 面の手前の偽陽性でセル単位に進むぶん、
    画面外へ抜ける前に面を跨ぐと判定されるレイが増える(終了条件の違いで、走査の効率差ではない)。使えるヒットは同率。
  - 画(既定同士・静止): lit mean|Δ| 1.0・32 超 0.42%(水面 0.81%・壁 0.03%)。SSR 項の非ゼロ 40.8 → 40.1%(Zen だけ 1.5%・FFX だけ 0.8%)。
    岸沿いの杭・舟の映り込みは拡大で同じ。静止 5 フレーム差の水面のちらつき 3.85 → 4.07(8 超 12.9 → 14.3%)、カメラ移動中の差 水面 32 超 0.45%・残像なし。
  - **結論: 時間は −8% で、使えるヒットは同率。** 反復数と深度読み出し回数が同じなので走査アルゴリズムの差ではなく、反復本体の書き方
    (方向の逆数を前計算して反復ごとの除算をなくす・select で mip を上下して分岐をなくす・mip0 の線形化を反復の外で 1 回)の差。
    終了条件の違い(面の手前の偽陽性をセル単位で進む → 画面外 −5pt・面の裏 +3pt)も含む。UE SSR 品質 3 との残りの差は走査カーネルの
    実装ではなく、レイ 1 本あたりの反復数(約 29 対 UE の歩数固定)と判定の厳密さの側にある。
  - **走査を FFX の階層走査に置き換え(2026-11-09。ユーザー決定)**。Zen 版の走査・`r.SSR.TraceKernel`・`r.SSR.StopBehind`(FFX は面を跨いだ所で
    必ず止まるので不要)・走査専用の切り分け旗(2 / 8 / 64)は削除。`TraceHiZ` は SSR と水面(`WaterTraceHiZ`)が共有するので、**水面の走査も
    FFX の走査になった**(薄い遮蔽物の背後へ抜けて歩き続けない)。②(`r.SSR.RoughTraceRoughness`)は歩数を半分にするだけになった
    (セル単位の判定は FFX の走査に含まれる)。SSR 合計 約 0.96ms(Trace 約 0.55)。画の差は上の A/B の通り(lit 32 超 0.42%・
    水面の静止ちらつき 1 割増・杭と舟の映り込みは同じ)。
- **SSSR の残りの部品を移植(2026-11-09。ユーザー決定「優れている所は移植」)**:
  - **ブルーノイズ**(`r.SSR.BlueNoise` 既定 1): FFX SDK v1.1.4 の SSSR の表(Heitz の SIGGRAPH 2019 標本器。Owen-scrambled Sobol +
    スクランブル・タイル)から、prepare_blue_noise_texture が毎フレーム計算する基底値(標本 0・次元 0, 1)を 128×128 × 2 の 8 bit に前計算して
    埋め込み(`Renderer/Private/Lighting/SsrBlueNoiseTable.cpp`・@thirdparty + 同フォルダの `FidelityFX-SDK.tps`・32 KB)。初回の AddPasses で
    ステージングから GPU へ写し、トレースが `(v + 0.5) / 256 + (frameIndex & 255) × 黄金比` の小数部で使う(FFX の SampleRandomVector2D)。
    `SampleReflectionDirectionWithRandom`(ReflectionRay.slang)で乱数を外から渡す。0 = 従来の Interleaved Gradient Noise。
  - **鏡面以外の最詳細 mip**(`r.SSR.MostDetailedMip`。FFX の既定は 1 = 粗い面のレイは Hi-Z の mip 0 = 半解像度の最近面で止め、発射元の深度も
    その mip から読む。`HiZTraceParams::mostDetailedMip`。鏡面と水面は 0)。**Zen の既定は 0**: 1 だと Trace 0.56 → 0.50ms(−0.065)だが、
    止めた位置の法線を全解像度の 1 テクセルから読むので輪郭で別の面の法線を拾い、背面棄却が 20 → 45%(水面 10 → 30%)、水面の SSR 項の
    平均 55 → 51・非ゼロ 40 → 38%。FFX は denoiser と環境マップの lerp で埋める前提。時間と画の交換なので採用しない(CVar で切替可)。
  - **厚みの信頼度**(`r.SSR.ThicknessFade` 既定 1): ヒットの信頼度に (1 − smoothstep(厚み/2, 厚み, 面の奥への距離))² を掛ける。FFX の ValidateHit は
    0 から落とすが、それだと深度の段差に正面から当たる普通のヒット(セル境界で面の奥に入る)まで暗くなり鏡の床に 2% の抜けが出たので、
    厚みの半分までは 1 にした(`SsrPassTest.MirrorReflectionHasNoHoles*`)。FFX の「発射元から 2 px 以内の自己ヒット棄却」は入れない
    (走査が発射元のセルを抜けてから始まるので不要で、床と壁の接線の映り込みが抜ける)。
  - 計測(c01・1080p・AA なし・新既定 = ブルーノイズ + 厚みの信頼度・mip 0): SSR 合計は直前と同じ 0.96ms(ブルーノイズ・厚みの信頼度は時間 0)。
    画は lit mean|Δ| 1.4・32 超 0.29%(水面 0.56%)、SSR 項の非ゼロ 40.1 → 39.9%・水面の平均 55.3 → 55.2(= 同じ)。
    静止 5 フレーム差の水面のちらつきはブルーノイズの有無で差なし(AA なし 4.02 対 4.04・TAA 2.61 対 2.63)= この物差しでは効果が見えない。
    ブルーノイズの利点は蓄積の収束(フレーム間の低食い違い)で、5 フレーム差では測れていない(未確認)。費用 0 なので FFX と同じ既定 1。
    **TAA 条件の denoiser**: 静止の水面のちらつき 2.78 → 1.81(−35%)、移動中の差 32 超 2.7%・残像なし。denoiser は +0.37ms の画質オプションのまま。
- **wave の残存レイ数による打ち切り**(`r.SSR.MinTraversalOccupancy`。FFX の min_traversal_occupancy。鏡面は対象外。**既定 0**。一度 4 に採用したが
  同日に取り消し: 分類がレイ一覧を wave 単位の atomic で詰めるので一覧の並び = wave の組が実行ごとに変わり、打ち切られるレイが変わって
  **非決定的**になる。同じ設定で c01 を 2 回撮ると lit の 8.1%・SSR 項の 20.6% が不一致(0 なら 0.06%・最大差 1)。RenderCheck の決定性
  (`repeat`)に反し、`distant-shadows` の INVALID の原因でもあった可能性が高い。下の 4 の計測値(画の差・ちらつき)にはこの実行間のばらつきが
  混ざっている。復活させるには一覧の詰め方を決定的(2×2 ごとの prefix sum)にする。参照実装は決定性を要求しないので 4 のまま):
  4 で Trace 0.71 → 0.63(lit mean|Δ| 1.1・32 超 0.46%・SSR 項 非ゼロ −1.3pt)、8 で 0.57(32 超 1.5%・非ゼロ −3.4pt)。打ち切られるのは
  壁 10% / 水面 4%(4 のとき)。局所と動画の確認(4): 差は水辺(岸沿いの杭・舟の細い映り込み)に集まり、拡大では杭の映り込みがわずかに
  痩せる程度で消えてはいない。静止 5 フレーム差の水面のちらつきは mean|Δ| 3.85 → 4.05(8 超 12.9 → 14.3%)で 1 割増、カメラ移動中の
  差は水面 32 超 0.47%・残像なし。8 は杭の映り込みの欠けが見えるので不採用。`r.SSR.MaxSteps 32` は Trace 0.43 だが水面の SSR 項が 56 → 22 で不可。UE 品質 2 の 0.09ms には届かない(近似マーチ + TAA 任せ)。

### 2-1-e. ノード登録の定型(2026-09-22)

`RenderPipelineNodeRegistry::Register<T>() / RegisterIfAbsent<T>(sealed) / Unregister<T>()` が kNodeId・factory・static Describe を型から取る。
新ノードの追加 = クラス 1 つ + `RegisterIfAbsent<T>()` 1 行(DefaultRenderPipelineNodes.cpp)。Pass に Describe を持たせる案は不採用
(GPU 実装が Pipeline の分岐と成果を知る結合が増える。RenderFrameContextCleanup.md §5-5)。

### 2-1-a. 共有マテリアルバッファの RenderGraph 依存(2026-09-06)

`MaterialSystem` は append-only の CPU 正本を `Flush(graph)`(Collect の PrepareScene)で差分 CopyBuffer する。読み手は
bindless index で直読みするため、**graph に読みを宣言しないと upload(CopyDst)との順序が張られない**
(未宣言だと CopyDst→SRV 遷移がエピローグまで遅れ、追記したフレームの描画がコピー中のバッファを読む)。契約は
`TGpuSceneArray` と同じ:

- 追跡ハンドルは `MaterialSystem::TrackedHandle(graph)`(1 グラフ 1 import。グラフ ID で重複防止。成長で再生成したら追跡をリセット)。
- 自前でパスを積む読み手(VisBuffer ラスタ/masked/追記・リゾルブ・パストレーサ・植生インポスタベイク)は
  `MaterialBufferRef`(= `GraphRef(graph)`)を受け取り、setup で `DeclareMaterialBufferRead(builder, ref)` を呼ぶ。
  宣言マスクは常に定常読み(SrvCompute|SrvNonPixel|SrvPixel)。部分集合を宣言すると RenderGraph が readUnion へ
  厳密に遷移して Srv→Srv バリアが毎フレーム往復するため固定にしている。例外 = async compute のパス
  (`RenderGraphBuilder::IsAsyncCompute()`)は SrvCompute だけを宣言する(定常マスクの SrvPixel はコンピュートキュー非互換)。
- draw list 経由の読み手(DrawPacket に index を焼き込み、G-Buffer/影/速度/ピッキング/半透明/水/ワイヤ等の多数ノードが
  実行)は個別宣言が現実的でないため、`Flush` が copy 直後に順序づけ専用パス **`MaterialUploadPublish`**
  (Read(定常マスク) + SideEffect・record 空)を積み、同一キュー上で後続の全パスより前に遷移を確定させる。
- 検証: `MaterialSystemGraphTest`(publish がバリア 1 を持つ / 追記なしはパス 0・宣言読みはバリア 0 / 成長で再追跡)。

寿命モデルの現状: 静的・bounded なランタイム向けの immutable arena(free/再利用/安定ハンドル無し)。エディタの
ライブ編集・ストリーミング・地形再生成を同等に扱うには、単なる free-list ではなく「ハンドル→offset/size/世代の
間接層」または「全参照差し替え+GPU fence 後の遅延再利用」が要る(GPU と draw record が生の byte offset を握るため)。
ビジュアル固定を優先して据え置き(§4)。

### 2-1-b. 幾何スペキュラ AA(2026-09-08)

1 ピクセルが覆う範囲でシェーディング法線が振れる量(= そのピクセルでは解像できない法線分布)を GGX の α² へ
畳み込み、遠景・高曲率・高密度メッシュで鏡面ハイライトがちらつくのを抑える。ちらつきを TAA に均させるのではなく、
原因である「未解像の法線分散」を粗さとして積分に入れる。海面が既にやっている
`OceanShading.WaterEffectiveRoughness`(未解像の傾き分散)と同じ考え方で、分散の出どころがスペクトルカスケードの
mip ではなくスクリーン空間微分になっただけ。

- **マテリアル単位の opt-in・既定 Off(2026-10-10)**: 出力ノードの `Specular Anti-Aliasing`(bool)を On にした生成マテリアルだけが
  `IMaterial.usesSpecularAntiAliasing()` を上書きし、G-Buffer の 2 経路と半透明 forward はそれが true のときだけ強度を渡す
  (Off のソースは従来とバイト同一。既定マテリアル・glTF 取り込みは Off)。水面は従来どおり常に掛ける。`r.SpecularAA` は全体のキルスイッチ。
  - 理由: glTF NormalTangentTest の金の球(実ジオメトリの球冠)で、外周の画面上 1px 未満の細い三角形が法線の画面微分を大きくし、
    粗さが 0.19 → 0.46 前後に上がって太陽の鏡面が縁に乗る(撮り分けで直接光だけに出ること・`r.SpecularAA=0` で消えることを確認)。
    画素内の実際の法線の広がりは一方向だけなのに等方 GGX(裾が長い)として扱う、この手法の近似の限界。強度 0.25 でも残った。
  - 他の実装: Filament はマテリアル単位で既定 Off(`MaterialBuilder` の `specularAntiAliasing`。ただし gltfio は glTF で On)、
    Unity HDRP・UE(Normal Curvature to Roughness)もマテリアル単位の設定(既定値はドキュメントに記載なし)。Khronos glTF Sample Viewer は持たない。
    TAA 前提の遅延描画ではちらつきの多くを TAA が均すので、遠景の細かい法線でちらつくマテリアルにだけ入れる。
- 実体は `ZnShaders.Shading.SpecularAa.FilterRoughnessGeometric`。出典は同モジュール冒頭に明記
  ([Kaplanyan et al. 2016] HPG / [Tokuyoshi, Kaplanyan 2019] I3D + JCGT 8(2))。
- **G-Buffer を書く 2 経路が同じ量・同じ式を使う**こと。ラスタ(`Material.MeshMaterialPixelStage`)は
  quad ヘルパーレーンが同一プリミティブなので暗黙 `ddx/ddy` でよい。VisBuffer リゾルブは 1 quad が複数三角形に
  またがるため **解析的微分**(uv/位置と同じくバリセントリックを ±1px で再評価)を渡す。
- 入力は**補間頂点法線**。法線マップ由来の分散は含まない(cook 側の mip フィルタで別途扱う = §4 残課題)。
- スイッチは `r.SpecularAA`(0/1)と `r.SpecularAA.Strength`(1 = 論文どおり)。両経路とも
  `PipelineCommon.h` の `SpecularAaStrength()` から取る。片方だけ掛けると `r.VisBuffer` の切り替えで粗さが変わる。
- 確認は viewmode の Roughness(G-Buffer の rm.r をそのまま表示 = 畳み込み後の値が出る)。
- **水面 forward(2026-09-16)**: `WaterMaterial.ShadeWater` も同じ強度(push 定数 `gSpecularAaStrength`)で
  `GeometricSpecularAaKernelAlpha2(ddx(N), ddy(N))` を取り、海面の未解像傾き分散(残差表)と **α² で足し合わせる**
  (帯域が違う = 重複しない。Ocean.md §6 2026-09-16)。太陽の軸別 α にも入れる。
- **太陽の角半径(2026-09-16)**: 平行光源は `GpuDirectionalLight.angularRadius`(rad。`DirectionalLightComponent` は度・既定 0.2665°)を
  持ち、遅延ライティング/水面の鏡面は `DeferredCommon.DirectionalLightSpecularDir`(角半径の円錐 = 距離 1 の球面光源として
  代表方向 + Karis のエネルギー正規化)で評価する。滑らかな面ほど効く(α ≈ sinθ/2 ≈ 0.0023 の水面・磨いた金属)。

### 2-2. 拡張ノードの書き方

```cpp
class FogOfWarNode final : public IRenderPipelineNode
{
public:
	ZEN_RENDER_PIPELINE_NODE(u8"Game.FogOfWar")
	explicit FogOfWarNode(const RenderPipelineBuildContext&) {}
	void Declare(RenderPipelineNodeDeclarationBuilder& b) const override
	{
		b.Phase(RenderPhase::AfterSky, 50).Requires<SceneColorProduct>().Modifies<SceneColorProduct>();
	}
	void BuildGraph(RenderFrame& ctx) override
	{
		const RGTextureHandle in{ ctx.Read<SceneColorProduct>() };
		ctx.Write<SceneColorProduct>(AddFogOfWarPass(ctx.graph, in, ctx.view));
	}
};
// 起動時: 語彙へ登録(これだけでは積まれない)
RenderPipelineNodeRegistry::Get().Register(FogOfWarNode::kNodeId, [](const RenderPipelineBuildContext& c)
	-> std::unique_ptr<IRenderPipelineNode> { return std::make_unique<FogOfWarNode>(c); });
// 構成: Recipe で採用(全 viewport なら既定 Recipe を差し替える / 特定 viewport なら pipeline.AddNode)
RenderPipelineRecipe recipe{ DefaultRenderPipelineRecipe(settings) };
recipe.InsertAfter(u8"Sky", u8"Game.FogOfWar").Disable(u8"Ssr").Replace(u8"Tonemap", u8"Game.FilmTonemap");
// Tonemap の差し替え先は FinalColor を Produces するだけ(露出は Exposure 成果を読む。オーバーレイは AfterOutput のノードが乗せる):
class FilmTonemapNode final : public IRenderPipelineNode
{
	ZEN_RENDER_PIPELINE_NODE(u8"Game.FilmTonemap")
	static void Describe(RenderPipelineNodeDeclarationBuilder& b)
	{
		b.Phase(RenderPhase::BeforeOutput, 10).Branches(RenderBranchMask::Main)
			.Requires<SceneColorProduct>().Requires<ExposureProduct>().Produces<FinalColorProduct>();
	}
	void BuildGraph(RenderFrame& ctx) override
	{
		const ExposureProduct::Type& exposure{ ctx.Read<ExposureProduct>() };
		ctx.Write<FinalColorProduct>(AddFilmPass(ctx.graph, ctx.Read<SceneColorProduct>(), exposure, ctx.outputWidth, ctx.outputHeight));
	}
};
// 登録は静的宣言付き(compile はインスタンスを作らずに検証し、通った構成だけ factory を呼ぶ):
RenderPipelineNodeRegistry::Get().Register(FilmTonemapNode::kNodeId, &MakeFilmTonemap, &FilmTonemapNode::Describe);
```

## 3. 他エンジンとの対応

| | 語彙/構成 | 順序 | フレームデータ | 分岐 |
|---|---|---|---|---|
| UE | 固定 Render*() + ViewExtension | 固定関数呼び順 | FViewInfo + RDG Blackboard | 関数内 if |
| URP | RendererFeature → ScriptableRenderPass | RenderPassEvent | ContextContainer | Setup で enqueue を選ぶ |
| O3DE | Pass Template / Pass Request(.pass) | パスツリー+スロット接続 | パスの Input/Output スロット | ParentPass の有効化 |
| Zen | NodeRegistry / Recipe | Declare(依存)→ compile | RenderFrame(型付き成果) | RenderBranch(事前選択) |

## 5. 内部解像度と出力解像度(アップスケーラの土台)

- `RenderView::Width()/Height()` = **内部(レンダー)解像度**。G-Buffer/ライティング/TAA/DOF 等、シーンを描く全パスはこれで確保する
  (既存パスは無改造)。`RenderView::OutputWidth()/OutputHeight()` = **出力解像度**(未設定なら内部と同じ)。
  `RenderFrame` も `width/height`(内部)と `outputWidth/outputHeight`(出力)を持つ。
- 結線層(ViewportRenderer)が viewport サイズを出力解像度にし、内部解像度を `r.RenderScale`(0.25..1)倍で決める。
  置き換え表示の分岐(Wireframe/DebugView)は等倍(アップスケーラを通らない)。TAA ジッタは内部解像度の ±0.5px。
- **出力解像度は成果 `OutputColorProduct{color, depth}`(Upscale ノード・AfterPostProcess+100)で表す**: アップスケーラの
  `UpscaledColorProduct{color}`(出力解像度の HDR)があればその色、無ければ `ResamplePass`(ZnShaders/PostProcess/Resample.slang)で
  バイリニアにフォールバックする。深度は出力解像度の R32_FLOAT へポイントでリサンプル。SceneColor / SceneDepth は**内部解像度のまま**
  (アップスケーラも差し替えない)。出力解像度で動く段(Tonemap / Fxaa / SceneOverlay)は OutputColor を Requires し、
  `ctx.outputWidth/outputHeight` を使う。Exposure は内部解像度の SceneColor を測光する(両分岐で同じ入力)。
- アップスケーラノードの契約: **AfterPostProcess 相・Main 分岐**で `Requires<SceneColor/SceneDepth/Velocity>` + `Produces<UpscaledColor>` +
  `ProvidesCapability<ITemporalJitterProvider>`、出力サイズは `ctx.outputWidth/outputHeight`。SceneColor を Modifies しない。
- ピッキング: `RequestPick(x, y)` は出力解像度(マウス)座標。Picking ノードが描画時に内部解像度へ写す(ID バッファは内部解像度)。
- (旧: アップスケーラが `Modifies<SceneColor>` で出力解像度へ差し替える契約は 2026-09-22 に廃止。上記のとおり別成果で渡す。)
  BeforePostProcess でなく AfterPostProcess なのは、DOF/MB/Bloom の各パスが `view.Width()` = 内部解像度で確保するため
  (出力解像度ポストは将来課題。ポスト後の HDR を再構成する = ブルーム/ボケも蓄積対象になる)。
- **ジッタ系列の能力**(`ITemporalJitterProvider`、RenderPipelineCapabilities.h): provider はパイプラインに 1 つ(Taa ノード = Halton(2,3) 8 位相、
  アップスケーラノード = 比の面積に応じた長い系列 + 品質段階からの内部解像度比)。結線層は `RenderPipeline::ResolveTemporalViewSetup(viewMode, request)`
  で `{active, renderScale, pixelX, pixelY}` を受け、内部解像度を決めてからピクセル → NDC(`ndc += 2 * px / renderSize`)で viewToClip へ注入する。
  置き換え表示の分岐とパストレーサは core が active=false・等倍を返す。純関数は `ZnRenderCore/TemporalJitter.h`(Halton / 位相数)。
- **r.AA**: 0=Off 1=TAA 2=FXAA **3=External**(外部アップスケーラのノードが AA を担う: Taa ノードは走らず、velocity は集め(Collect/Velocity は
  `IsTemporalVelocityWanted`)、ジッタは provider が決める)。`r.XeSS 1` は r.AA 3 を含意する(プラグインの CVar コールバックが同期)。
- **密な MV**(`ZnRenderer/Upscale/UpscalerVelocityPass.h`、Passes/UpscalerVelocity.slang): エンジン velocity(UV 空間・動的メッシュのみ)を
  SDK の低解像度 MV 規約(全画素・内部解像度ピクセル・現在 → 前フレーム・非ジッタ)へ変換する。静的画素は depth + prevViewProj のカメラ再投影
  (TAA resolve の静的経路と同じ式)、空は無限遠。
- テスト: RenderPipelineBranch に内部 1/2・3/4 のフレーム(同一フレームで比率の違う 2 viewport 含む)。最終画像が常に
  出力解像度であること・宣言違反 0・検証レイヤ 0 を確認。

## 6. RHI のネイティブ資源公開(D3D12)

- `rhi::Device::GetD3D12Resource(TextureHandle | BufferHandle)` → `ID3D12Resource*`(所有は RHI。AddRef しない。ハンドル寿命内)。
  `GetD3D12Device()` / `CommandContext::GetD3D12CommandList()` は既存。
- **レイアウト契約**: RenderGraph のパス内では、builder で宣言したアクセスに対応する enhanced barrier レイアウト
  (`rhi::Device::GetD3D12BarrierLayout(PipelineAccess)`。RenderGraph が引くバリアと同じ写像)にある。外部コードが独自に
  遷移したら、パスを抜ける前に同じレイアウトへ戻す。旧来の D3D12_RESOURCE_STATES は使わない。
- `RenderGraph::GetTextureDesc(RGTextureHandle)` を構築時に読める(入力と同じフォーマット/サイズで出力を作る用)。
- テスト: RhiTest.NativeResourceAccessors。
- `rhi::CommandContext::RestoreGlobalBindings()`: 外部 SDK が command list へ直接記録した後に bindless ヒープとグローバルルート
  シグネチャを張り直す(SDK は自分のヒープ/ルートシグネチャ/PSO を設定して戻る。ルート CBV は失われるので次のパスが設定し直す)。
- XeSS SDK の配布と利用は §7。

## 7. XeSS プラグイン(XessUpscaler モジュール)

- **配布**: ZenDeps.json の "XeSS" パッケージ(Intel XeSS SDK 3.0.2、超解像部分のみ Filter 抽出)を ZenDependencies が
  `Engine/Thirdparty/XeSS` へ展開し、`XeSS.sharpmake.cs`(XeSSProject)が inc/・libxess.lib・libxess.dll コピー・`ZEN_WITH_XESS=1` を
  供給する。単一パッケージの再取得は `ZenDependencies.exe install ZenDeps.json --platform Windows --package XeSS`。
  xessGetVersion は SDK 番号ではなく libxess の番号(SDK 3.0.2 同梱 = 2.0.2)。
- **モジュール** プラグイン `Engine/Plugins/XeSS`(`XeSS.zplugin`)の Runtime モジュール `Native/XessUpscaler`(XessUpscalerProject。
  Win64 専用。Debug=DLL / 他=静的 lib。Renderer に public 依存・XeSS SDK に private 依存 = Renderer 本体は SDK を知らない)。
  Entry へのリンクと起動時の `ModuleManager::LoadModule` は解決結果(.zplugin + プロジェクトの選択)から PluginCatalog が決める(Plugins.md §3・§5。無くても起動は続く)。
  テストは `Zen-XeSSTests.exe`(`Plugins/XeSS/Tests/XeSSTests`)。公開 API は `ZnXessUpscaler/XessUpscaler.h`
  (RegisterXessUpscaler / UnregisterXessUpscaler / IsXessSdkAvailable / QueryXessSdkVersion / DidXessUpscaleLastRender)。
- **ノード** `XeSS.Upscaler`(AfterPostProcess・Main): 入力 = ポスト後 HDR(内部解像度)+ SceneDepth + Velocity(UpscalerVelocityPass で密な
  ピクセル MV へ)。出力 = 出力解像度の HDR(UAV)。SceneColor を差し替え UpscaledColor を Produces = Output はリサンプルしない。
  SDK コンテキストはノード所有(パイプライン = viewport 専属)。出力解像度/品質の変化で `xessD3D12Init` し直し、破棄前に `WaitIdle`。
  RenderGraph の compute パスで入力 3 枚を SrvCompute・出力を UavCompute と宣言し(= SDK が要求する状態)、execute ラムダで
  `GetD3D12Resource` を渡して `xessD3D12Execute` → `RestoreGlobalBindings`。初期化フラグ = INVERTED_DEPTH | ENABLE_AUTOEXPOSURE
  (HDR の非プリエクスポーズ入力・低解像度 MV・非ジッタ MV)。履歴リセット = 初回/view 切替/入力解像度変化/フレーム飛び/履歴世代の変化
  (判定とジッタの変換は共通の入口 `TemporalUpscalerInputs` / `TemporalUpscalerHistory`。Docs/Design/TemporalAntiAliasing.md §6)。
- **ジッタ規約の写像**: エンジンの NDC ジッタ(`view.Jitter*`、ndc += 2 * px / size)→ 内部解像度ピクセル。XeSS の jitterOffsetY は
  射影行列 [2][1] から**減算**する規約なので y を反転して渡す。MV は「現在 → 前フレーム(prev = cur + mv)・ピクセル・y 下向き」。
- **CVar**: `r.XeSS`(0=Off 既定 / 1=On。On で r.AA を 3=External にし、Recipe カスタマイザが Taa → XeSS.Upscaler に差し替える。
  Off で r.AA を 1 に戻す)、`r.XeSS.Quality`(0=NativeAA 1.0x / 1=UQ+ 1.3x / 2=UQ 1.5x / 3=Q 1.7x / 4=Balanced 2.0x 既定 /
  5=Perf 2.3x / 6=UltraPerf 3.0x / -1=r.RenderScale に従う)。
- **テスト**: RendererTests XessUpscaler.*(SDK バージョン / Recipe カスタマイザの差し替えと世代 / 実パイプライン 1/2 解像度で
  xessD3D12Execute・出力解像度・宣言違反 0・検証レイヤ 0・r.XeSS 0 で標準構成へ復帰)。SDK 初期化不能な環境はフォールバック確認のみ。
- **残**: 実機目視(ジッタ符号/MV 規約の最終確認は目視が要る)、出力解像度ポスト(DOF/MB/Bloom を XeSS の後へ)、反射マスク
  (半透明/水面の RPM)、露出テクスチャ連携(自動露出を SDK 内蔵からエンジンの AutoExposure へ)、FSR/DLSS の同型プラグイン。

## 4. 残課題

- MaterialSystem の寿命モデル(ブロック解放/再利用/安定ハンドル。§2-1-a)。

- 成果タグの型は trivially copyable に限る(ハンドル束)。ストアは compile 済み配置の固定 slot(arena に 1 回 bind)。
  型指紋は名前 + サイズ + 整列(RTTI 無し)なので、同サイズ・同整列の別型に同じ名前を付けると区別できない — 名前が成果の同一性の契約。
- 能力は現状 2 つ(PickingServices / TemporalJitterProvider。OutputServices は 2026-09-22 に成果+AfterOutput ノードへ分解して廃止)。
  内部結合が残る標準ノードは sealed(登録簿が差し替えを拒否)。
  差し替え対象にする段階で能力へ昇格させ sealed を外す。
- Recipe はまだ C++ のみ(NodeRequest{instanceId,typeId,params} はアセット化と同形)。params は float のみ = **型・範囲・既定値・
  schema version・migration は未**。アセット化の前に versioned typed schema を定義する(据え置き。登録簿の GUID/ABI version も同時期)。
- 並列構築: 計画は不変・実行状態は view ごと(ViewportHistory)なので構造上は可能だが、実際に複数スレッドから Render を呼ぶ検証は未。
- アップスケーラプラグインの土台は済(Taa 独立ノード / ITemporalJitterProvider / AaMode External / Recipe カスタマイザ / XeSS = §7)。
  残 = 反射マスク成果(任意)、出力解像度ポスト、FSR/DLSS。ビルド形態は Profile/Release が静的ライブラリなので、プラグインは同じ exe に
  リンクする別モジュール(DLL ロードは Debug のみ)。
- Rebuild(登録簿世代)は AddNode で足した所有ノードを復元できない(登録簿に無い)。プラグインのノードは登録簿 + Recipe で表すこと。
- include は「ヘッダの宣言識別子 × TU の使用識別子」で削減済み(1,105 → 590 行。IWYU 相当のツールが無いため自作。メンバ経由でしか現れない ShaderLibrary/PsoCache/RenderView/ViewportHistory/RenderGraph は使用パターンで残す)。
- 実機目視(エディタ viewport)は未。GPU テスト: FullPipelineStability(+宣言違反 0)/ **RenderPipelineBranch(Wireframe/DebugView 分岐・
  同一フレームの複数 viewport を順序違いで・宣言違反 0・検証レイヤ 0)** / VolumetricFogPipeline / PostProcessPass / MeshletVisBuffer /
  RenderPipelineNodes(compile・分岐列・Recipe/NodeRequest・LastKnownGood+transactional AddNode・instanceId 重複・分岐別/相の検証・型指紋・
  Modifies 曖昧順序・Output 差し替え(能力)・登録簿の同 id 差し替え・sealed 拒否・世代と transactional Rebuild・**RebuildStalePipelines の
  失敗計上とフォールバック(failed → unload 不可 / fellBack → 標準 Recipe)**)/
  RenderPipelineProducts(配置とストアの宣言強制・相の逆行。デバイス不要)。
