# RenderPipeline 設計(Recipe → compile → 実行計画 / 型付き成果 / 分岐)

作成: 2026-09-05。状態: **実装済**(Renderer/Entry/RendererTests/RenderIntegrationTests ビルド通過。GPU テストは末尾)。
第 2 レビュー(同日)対応済: 能力(Capability)による Output 差し替え、分岐別の検証、Declare の実行時強制、成果の固定 slot、
PrepareScene のエンジンフレーム境界、NodeRequest(instanceId/params)、検証ポリシー(Fail / LastKnownGood)、登録簿世代と Rebuild。
第 3 レビュー(2026-09-06)対応済: 能力は成果を読まない(引数渡し)、PrepareScene は分岐非依存・view 無し文脈(RenderScenePrepareContext)、
scene 共有 feature へは device フレーム番号、成果の生成相(ViewPrepare/GraphBuild)の compile/実行時検査、実行状態(RenderPipelineExecution =
RenderViewState 所有)の分離で計画は不変・並列構築可、同一位相キーの Modifies 曖昧順序をエラー、sealed ノード(登録簿が差し替え拒否)、
**静的 Describe → compile → 通った構成だけ実体化**、transactional な AddNode/Rebuild(失敗時は既存の計画/実体が無傷)。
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
RenderPipelineContext        … 型付き成果ストア(Read/TryRead/Write。URP の ContextContainer / UE RDG の Blackboard)
        │                       + 能力(Capability<C>: ノードの振る舞いの契約。IOutputServices / IPickingServices)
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
   **実行状態は計画から分離**: 成果ストアと診断(skipWarned/violations)は `RenderPipelineExecution`(RenderViewState 所有)にあり、
   `RenderPipelinePlan` は不変・共有可能 = 同じパイプラインで別 state の view を並列に構築できる。
   誰が書くかは Declare が唯一の真実。SceneColor の現在値はここだけ(Blackboard の二重書きは廃止)。
   パス私有型の成果(シャドウ行列群・メッシュレット出力)は Renderer 内部の InternalProducts.h。
4'. **振る舞いは能力(Capability)で引く**: 成果はデータ、能力はサービス(`RenderPipelineCapabilities.h`)。Output は
   `IOutputServices`(露出解決 / 置き換え表示へのオーバーレイ合成 / 選択アウトライン・アイコンの有無)、Picking は
   `IPickingServices` を `ProvidesCapability<C>()` + `QueryCapability()` で提供し、Wireframe/DebugView/Collect は
   `RequiresCapability<C>()` + `ctx.pipeline.Capability<C>()` で引く(具象ノード型への FindNode 依存は無い)。
   能力はパイプライン単位の singleton(分岐を跨いで使う。provider 重複はエラー、Requires したノードでは non-null 保証)。
   **能力の実装は成果ストアを読まない**(必要な値は引数で受ける: AddExposurePasses(ctx, sceneColor) / AddReplacementOverlayPasses(ctx, ldr,
   selection) / AddWireframePickPasses(ctx, picking))。成果アクセスの監査は呼び出し元ノードの宣言で行われるため。
   → Recipe で `Replace(u8"Output", u8"Game.FilmOutput")` しても、FilmOutput が同じ能力を提供すれば置き換え表示はそのまま動く。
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
8. **Recipe は NodeRequest 列**: `{instanceId, typeId, params}`。同じ型を 2 回積むときは instanceId を分ける
   (`Add(u8"Game.Blur", u8"Blur.Near")`)。FindNode<T> は実行順で最初、FindNode(instanceId) は個別。AddNode したノードも
   Recipe に要求として追記される(`Recipe()` が常に現在の構成)。同じ成果を差し替える(Modifies)ノード同士が**同じ位相キー**で
   After/Before の到達関係を持たないときは曖昧として compile エラー(順序を明示する。位相キーが違えば宣言された順)。
9. **失敗モード**: `RenderPipelineDesc::validationPolicy`。`Fail`(既定・開発時)= 全件ログ + `ZEN_EXPECTS` で落とす。
   `LastKnownGood` = 直前に検証を通った計画を使い続ける(無ければ違反ノードを外した計画)。アサート無効ビルドでは Fail も
   自動的に LastKnownGood と同じ挙動。直近の compile のエラーは `LastCompileErrors()`。
10. **登録簿の世代**: `RegisterDefaultRenderPipelineNodes()` は**未登録の id だけ**登録する(RenderSystem 生成時と
   RenderPipeline 生成時。プラグインが同じ id "Output" を差し替えていても標準実装で上書きしない)。Register/Unregister で
   `Generation()` が進み、`RenderSystem::RebuildStalePipelines()` が古い世代のパイプラインを Recipe から作り直す
   (プラグイン unload 前に呼ぶ。AddNode で足した所有ノードは登録簿に無いので失われる=警告)。

## 2. 構造

```
Public/ZnRenderer/Pipeline/
  RenderPhase.h              … 位相(既定優先度)+ RenderBranch/RenderBranchMask(Overlaps/Includes/RenderBranchName)
  RenderPipelineDeclaration.h… ノード宣言(RenderPipelineNodeDeclaration)+ 成果の型指紋 + アクセス種別(Allows)
  IRenderPipelineNode.h      … ノード契約(Declare/PrepareScene/PrepareView/BuildGraph/QueryCapability)、宣言ビルダ、BuildContext
                               (request 付き)、RenderPipelineNodeRegistry(id → factory・Generation)、ZEN_RENDER_PIPELINE_NODE
  RenderPipelineCapabilities.h … 能力の契約(IOutputServices / IPickingServices)
  RenderPipelineProducts.h   … RenderPipelineProductLayout(固定 slot 配置)/ RenderPipelineProductStore(宣言強制)と公開の成果タグ
                               (DrawLists/SunTransmittance/GBuffer/Ssao/Ssr/LightInputs/SceneColor/SceneDepth/SssDiffuse/PathTracerState/
                               SkyLuts/FogVolume/Velocity/ThinLayer/FinalColor)
  RenderPipelineContext.h    … RenderScenePrepareContext(scene 準備。view 無し)/ RenderPipelineContext(固定文脈 + frameIndex + 成果ストア参照)
  RenderPipelineExecution.h  … 実行状態(成果ストア・skipWarned・violations。RenderViewState 所有)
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
| 0 | Collect | (能力: Output/Picking は任意) | DrawLists, SunTransmittance(**ViewPrepare**・地形 LOD もここ), MeshletShadowContext。PrepareScene = マテリアル flush + スキニング | All |
| 10 | Wireframe | DrawLists, 能力 OutputServices | FinalColor | Wireframe |
| 100 | GBuffer | DrawLists | GBuffer, MeshletCull | Main+Debug |
| 200 | Decal | GBuffer | modifies GBuffer | |
| 300 | Shadow | DrawLists, GBuffer | ShadowMaps / modifiesIfPresent MeshletShadowContext | |
| 310 | CloudShadow | — | CloudShadow | |
| 400 | Environment | GBuffer, ShadowMaps, SunTransmittance, After(Shadow) | (SkyLight/プローブ焼き。ベイク状態は前フレームのオブジェクト参照) | |
| 500 | Ssao | GBuffer | Ssao | |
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
| 910 | Water | DrawLists, SceneColor, SceneDepth, ShadowMaps, ClusterGrid, SunTransmittance, LightInputs (+FogVolume, CloudShadow, PathTracerState) | modifies SceneColor / modifiesIfPresent Velocity | |
| 920 | Translucent | DrawLists, SceneColor, SceneDepth | modifies SceneColor | |
| 1000 | DebugSpheres | SceneColor, SceneDepth, LightInputs, ProbeBake (+PathTracerState) | modifies SceneColor | |
| 1100 | PostProcess | SceneColor, SceneDepth, DrawLists, MeshletCull (+Ssr, ThinLayer, PathTracerState) | modifies SceneColor / modifiesIfPresent Velocity | |
| 1200 | DebugView | GBuffer, SceneColor, SceneDepth, MeshletCull, LightInputs (+Ssao), 能力 OutputServices | FinalColor | DebugView |
| 1300 | Output | SceneColor, SceneDepth, DrawLists (+Velocity) | FinalColor / 能力 OutputServices | Main |

FinalColor は分岐ごとに別 producer(Wireframe / DebugView / Output)。compile は分岐が重ならない限り重複 producer を許す。
`DefaultRenderPipelineRecipe(settings)`: editorOverlays=false → Picking を外す、enableSsr=false → Ssr を外す(SSS は独立)。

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
	void BuildGraph(RenderPipelineContext& ctx) override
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
recipe.InsertAfter(u8"Sky", u8"Game.FogOfWar").Disable(u8"Ssr").Replace(u8"Output", u8"Game.FilmOutput");
// Output の差し替え先は IOutputServices を提供する(Wireframe/DebugView/Collect が要求する):
class FilmOutputNode final : public IRenderPipelineNode, public IOutputServices
{
	ZEN_RENDER_PIPELINE_NODE(u8"Game.FilmOutput")
	void Declare(RenderPipelineNodeDeclarationBuilder& b) const override
	{
		b.Phase(RenderPhase::BeforeOutput).Branches(RenderBranchMask::Main)
			.Requires<SceneColorProduct>().Produces<FinalColorProduct>().ProvidesCapability<IOutputServices>();
	}
	void* QueryCapability(StringId c) noexcept override
	{
		return c == StringId{ IOutputServices::kCapabilityName } ? static_cast<IOutputServices*>(this) : nullptr;
	}
	// ... AddExposurePasses(ctx, sceneColor) / AddReplacementOverlayPasses(ctx, ldr, selection) / ManualExposure / HasSelectionOutline / HasEditorIcons
	//     (能力の実装は ctx.Read しない。値は引数で受ける)
};
// 登録は静的宣言付き(compile はインスタンスを作らずに検証し、通った構成だけ factory を呼ぶ):
RenderPipelineNodeRegistry::Get().Register(FilmOutputNode::kNodeId, &MakeFilmOutput, &FilmOutputNode::Describe);
```

## 3. 他エンジンとの対応

| | 語彙/構成 | 順序 | フレームデータ | 分岐 |
|---|---|---|---|---|
| UE | 固定 Render*() + ViewExtension | 固定関数呼び順 | FViewInfo + RDG Blackboard | 関数内 if |
| URP | RendererFeature → ScriptableRenderPass | RenderPassEvent | ContextContainer | Setup で enqueue を選ぶ |
| O3DE | Pass Template / Pass Request(.pass) | パスツリー+スロット接続 | パスの Input/Output スロット | ParentPass の有効化 |
| Zen | NodeRegistry / Recipe | Declare(依存)→ compile | RenderPipelineContext(型付き成果) | RenderBranch(事前選択) |

## 4. 残課題

- 成果タグの型は trivially copyable に限る(ハンドル束)。ストアは compile 済み配置の固定 slot(arena に 1 回 bind)。
  型指紋は名前 + サイズ + 整列(RTTI 無し)なので、同サイズ・同整列の別型に同じ名前を付けると区別できない — 名前が成果の同一性の契約。
- 能力は現状 2 つ(OutputServices / PickingServices)。内部結合が残る標準ノードは sealed(登録簿が差し替えを拒否)。
  差し替え対象にする段階で能力へ昇格させ sealed を外す。
- Recipe はまだ C++ のみ(NodeRequest{instanceId,typeId,params} はアセット化と同形)。params は float のみ = **型・範囲・既定値・
  schema version・migration は未**。アセット化の前に versioned typed schema を定義する(据え置き。登録簿の GUID/ABI version も同時期)。
- 並列構築: 計画は不変・実行状態は view ごと(RenderViewState)なので構造上は可能だが、実際に複数スレッドから Render を呼ぶ検証は未。
- Rebuild(登録簿世代)は AddNode で足した所有ノードを復元できない(登録簿に無い)。プラグインのノードは登録簿 + Recipe で表すこと。
- include は「ヘッダの宣言識別子 × TU の使用識別子」で削減済み(1,105 → 590 行。IWYU 相当のツールが無いため自作。メンバ経由でしか現れない ShaderLibrary/PsoCache/RenderView/RenderViewState/RenderGraph は使用パターンで残す)。
- 実機目視(エディタ viewport)は未。GPU テスト: FullPipelineStability(+宣言違反 0)/ **RenderPipelineBranch(Wireframe/DebugView 分岐・
  同一フレームの複数 viewport を順序違いで・宣言違反 0・検証レイヤ 0)** / VolumetricFogPipeline / PostProcessPass / MeshletVisBuffer /
  RenderPipelineNodes(compile・分岐列・Recipe/NodeRequest・LastKnownGood+transactional AddNode・instanceId 重複・分岐別/相の検証・型指紋・
  Modifies 曖昧順序・Output 差し替え(能力)・登録簿の同 id 差し替え・sealed 拒否・世代と transactional Rebuild)/
  RenderPipelineProducts(配置とストアの宣言強制・相の逆行。デバイス不要)。
