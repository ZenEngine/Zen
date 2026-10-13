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
                               SkyLuts/FogVolume/Velocity/ThinLayer/UpscaledColor/Exposure/FinalColor)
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
| 510 | Ssr | GBuffer | Ssr | |
| 520 | Picking | DrawLists, GBuffer, MeshletCull | 能力 PickingServices | |
| 530 | LightInputs | After(Environment) | LightInputs | |
| 540 | RayTracing | LightInputs | ProbeBake | |
| 550 | Lighting | GBuffer, ShadowMaps, LightInputs, SunTransmittance, ProbeBake (+Ssao, Ssr, CloudShadow) | SceneColor, SceneDepth, SssDiffuse, ClusterGrid | |
| 600 | Subsurface | SceneColor, SceneDepth, GBuffer (+SssDiffuse) | modifies SceneColor | |
| 610 | PathTracer | LightInputs, SceneColor | modifies SceneColor / PathTracerState | |
| 700 | Sky | SceneColor, SceneDepth, LightInputs | modifies SceneColor / SkyLuts | |
| 800 | VolumetricFog | SceneColor, SceneDepth, ShadowMaps, SunTransmittance, ClusterGrid, LightInputs (+CloudShadow, PathTracerState) | modifies SceneColor / FogVolume(**ViewPrepare**) | |
| 900 | Velocity | DrawLists, SceneDepth, MeshletCull | Velocity | |
| 450+40 | HairShadow | LightInputs | HairShadowMaps(Lighting / Translucent / Effect / Hair が Optional で受ける。`StrandHair.md` §6.3) | Main |
| 900+5 | Hair | SceneColor, SceneDepth (+ShadowMaps, LightInputs, ClusterGrid, CloudShadow, SunTransmittance, ProbeBake, PathTracerState) | modifies SceneColor / modifiesIfPresent Velocity(SceneDepth へも書く。`StrandHair.md` §4.1) | Main |
| 910 | Water | DrawLists, SceneColor, SceneDepth, ShadowMaps, ClusterGrid, SunTransmittance, LightInputs (+FogVolume, CloudShadow, PathTracerState, SkyLuts, ProbeBake) | modifies SceneColor / modifiesIfPresent Velocity | |
| 920 | Translucent | DrawLists, SceneColor, SceneDepth | modifies SceneColor | |
| 1000 | DebugSpheres | SceneColor, SceneDepth, LightInputs, ProbeBake (+PathTracerState) | modifies SceneColor | |
| 1100 | Taa | SceneColor, SceneDepth, DrawLists, MeshletCull (+PathTracerState) | modifies SceneColor / modifiesIfPresent Velocity / 能力 TemporalJitterProvider | |
| 1100+10 | PostProcess | SceneColor, SceneDepth, DrawLists, MeshletCull (+Ssr, ThinLayer, PathTracerState) | modifies SceneColor / modifiesIfPresent Velocity | |
| 1200 | (XeSS.Upscaler: プラグイン) | SceneColor, SceneDepth, Velocity (+PathTracerState) | **UpscaledColor{color}**(出力解像度の HDR。SceneColor は触らない)/ 能力 TemporalJitterProvider | Main |
| 1200+50 | Exposure | SceneColor(**内部解像度**。両分岐で同じ測光入力) | Exposure(manualExposure / autoState。Auto なら自動露出パスを積む = 適応は 1 フレーム 1 回) | Main+Debug |
| 1200+100 | Upscale | SceneColor, SceneDepth (+UpscaledColor) | **OutputColor{color, depth}**(出力解像度。UpscaledColor があればその色、無くて内部≠出力ならバイリニア、深度はポイント。内部=出力ならハンドル素通し=**それでも必ず生成**) | Main |
| 1200+75 | LocalExposure | SceneColor(内部解像度・測光と同じ色), Exposure | LocalExposure(ピボット相対の log 輝度のグリッド。**無効なフレームは書かない**。SceneColor は書き換えない。LocalExposureImplementationPlan.md) | Main |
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
  hybrid は HW だけ(既定)とほぼ互角の速さで、既定は HW のまま(hybrid は単相で、二相との両立は未実装)。
- **二相**(`r.VisBuffer.Occlusion.TwoPhase`、既定 1。HW ラスタ = `r.VisBuffer.SwRaster 0` のときだけ):
  相1 = 前フレームの Hi-Z でカリングし、隠れたクラスタは退避 → 描く → 相1 の深度から今フレームの Hi-Z(`hzb1`)→
  相2 = 退避分を `hzb1` で判定し直して追記で描く。次フレームへ渡す Hi-Z は `hzb1`(相2 の復活分は次フレームの遮蔽物に入らない)。
  SW / hybrid は単相で、動いて新たに見えたものが 1 フレーム遅れて出る。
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
  - シャドウ `r.Shadow.Meshlet.Occlusion.MinHzbTexels`: 既定 32 のまま(閾値 1 は未検証。シャドウのオクルージョンは 2026-10-13 に既定 2 =
    受光面の再投影になった = `ShadowReceiverReprojectionGpuFit.md` §7・§8。32 はその既定化の検証の前提のまま)。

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
- 止まった空では 1080p で約 0.96ms(プリフィルタ 0.9 + SH + キューブ展開)が消える。時刻を動かすと毎フレーム焼く(従来どおり)。
- 焼き直しを飛ばしたフレームは import しない。結果は直前のキャプチャが `PublishForBindlessReads` で SRV へ公開した状態のまま読まれる。
- テスト: `SkyLightUnitsTest.ProceduralSkyRecapturesOnlyWhenTheSkyInputsChange`(LUT だけ差し替えて SH が変わらない = 焼いていない、
  視線・解像度・水平位置・数 m の上下では焼かない、高度 28 m・太陽・媒質で焼く、同じフレームの 2 つ目のビューでは焼かない)。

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
