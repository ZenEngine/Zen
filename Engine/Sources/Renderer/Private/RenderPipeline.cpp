#include <ZnRenderer/PostProcess/PostProcessRegistry.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderViewState.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h> // Device::FrameCount(PrepareScene のフレーム境界)
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Profiling/Profiler.h>
#include "Pipeline/PipelineCommon.h"
#include "Pipeline/Nodes/PathTracerNode.h"
#include "Translucency/TranslucentPass.h" // kSceneColorHdrFormat
#include <algorithm>
#include <cstring>
#include <utility>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogRenderPipeline, Info, All);

	RenderPipelineContext::RenderPipelineContext(RenderPipeline& pipeline_, RenderPipelineProductStore& products_,
		RenderGraph& graph_, const RenderScene* scene_, RenderView& view_, RenderViewState& state_, const RenderBranch branch_,
		const uint64_t frameIndex_)
		: pipeline{ pipeline_ }
		, graph{ graph_ }
		, scene{ scene_ }
		, view{ view_ }
		, state{ state_ }
		, meshletScene{ scene_ != nullptr ? &scene_->GetMeshletScene() : nullptr } // シーン寿命(RenderScene 所有)
		, width{ view_.Width() }
		, height{ view_.Height() }
		, outputWidth{ view_.OutputWidth() }
		, outputHeight{ view_.OutputHeight() }
		, branch{ branch_ }
		, frameIndex{ frameIndex_ }
		, products{ products_ }
	{
	}

	RenderPipeline::RenderPipeline(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache,
		const RenderPipelineDesc& settings)
		: RenderPipeline{ device, shaders, psoCache, DefaultRenderPipelineRecipe(settings), settings }
	{
		_recipeIsDefault = true; // Rebuild で標準 Recipe を再生成する(登録簿の Recipe カスタマイザを反映)
	}

	RenderPipeline::RenderPipeline(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache,
		const RenderPipelineRecipe& recipe, const RenderPipelineDesc& settings)
		: _device{ device }
		, _shaders{ shaders }
		, _psoCache{ psoCache }
		, _settings{ settings }
		, _recipe{ recipe }
	{
		Build build{ Compile(/*reuseExisting=*/false) };
		(void)Accept(build); // 初回は代替が無いので(Fail policy のアサート後も)そのまま採用する
		Adopt(std::move(build));
	}

	RenderPipeline::~RenderPipeline()
	{
		_plan.reset();
		// 逆順破棄(後段のノードが前段の所有物を参照し得るため。unique_ptr の vector は前から壊れる)。
		while (!_owned.empty())
		{
			_owned.pop_back();
		}
	}

	RenderPipeline::Build RenderPipeline::Compile(const bool reuseExisting)
	{
		// 標準ノードは「未登録の id だけ」登録する = プラグインが同じ id を差し替えていても上書きしない。
		RegisterDefaultRenderPipelineNodes();
		RegisterDefaultPostProcessEffects();
		const RenderPipelineNodeRegistry& registry{ RenderPipelineNodeRegistry::Get() };

		// ---- 候補列(Recipe 順)。既存実体は instanceId で流用(reuseExisting)、無ければ登録簿の静的宣言 + factory ----
		std::vector<RenderPipelineNodeCandidate> candidates{};
		std::vector<StringId> missing{};
		candidates.reserve(_recipe.Nodes().size());
		for (const RenderPipelineNodeRequest& request : _recipe.Nodes())
		{
			RenderPipelineNodeCandidate candidate{};
			candidate.instanceId = request.instanceId;
			candidate.typeId = request.typeId;
			candidate.request = &request;
			if (reuseExisting)
			{
				for (const Owned& owned : _owned)
				{
					if (owned.instanceId == request.instanceId)
					{
						candidate.instance = owned.node.get();
						break;
					}
				}
			}
			if (candidate.instance == nullptr)
			{
				const RenderPipelineNodeType* const type{ registry.Find(request.typeId) };
				if (type == nullptr)
				{
					missing.push_back(request.instanceId);
					continue;
				}
				candidate.describe = type->describe;
				candidate.factory = type->factory;
			}
			candidates.push_back(candidate);
		}

		Build build{};
		build.plan = RenderPipelinePlan::Compile(Span<const RenderPipelineNodeCandidate>{ candidates.data(), candidates.size() },
			Span<const StringId>{ missing.data(), missing.size() });

		// ---- 検証を通った候補だけインスタンス化(PSO 等の GPU 資源はここで初めて確保される)。既存実体はそのまま参照 ----
		std::vector<IRenderPipelineNode*> enabledNodes{};
		for (const RenderPipelinePlan::Entry& entry : build.plan->entries)
		{
			if (!entry.enabled)
			{
				continue;
			}
			const RenderPipelineNodeCandidate& candidate{ candidates[entry.recipeIndex] };
			if (candidate.instance != nullptr)
			{
				enabledNodes.push_back(candidate.instance);
				continue;
			}
			const RenderPipelineBuildContext context{ _device, _shaders, _psoCache, _settings, candidate.request };
			std::unique_ptr<IRenderPipelineNode> node{ candidate.factory(context) };
			ZEN_CHECK_MSG(node != nullptr, u8"ノードの factory が null を返しました(積まないなら Recipe から外す)");
			enabledNodes.push_back(node.get());
			build.created.push_back(Owned{ std::move(node), entry.declaration.id, /*fromRecipe=*/true });
		}
		build.plan->Bind(Span<IRenderPipelineNode* const>{ enabledNodes.data(), enabledNodes.size() });
		return build; // 採用しなければ created は破棄され、_owned は無傷(transactional)
	}

	bool RenderPipeline::Accept(const Build& build)
	{
		_lastErrors = build.plan->errors;
		if (build.plan->errors.empty())
		{
			return true;
		}
		if (_settings.validationPolicy == RenderPipelineValidationPolicy::Fail)
		{
			// 開発時: 構成ミスはその場で直す(全件はログ済み)。アサート無効ビルドでは下の LastKnownGood と同じ挙動。
			ZEN_EXPECTS_MSG(false, u8"[RenderPipeline] 構成の検証に失敗しました(%u 件。ログ参照)", static_cast<unsigned>(build.plan->errors.size()));
		}
		if (_plan != nullptr && _plan->errors.empty())
		{
			ZEN_LOG(LogRenderPipeline, Error,
				u8"[RenderPipeline] 検証エラー {Count} 件。直前に検証を通った計画と実体を使い続けます(新しい構成は反映されません)",
				static_cast<uint32_t>(build.plan->errors.size()));
			return false;
		}
		return true; // 代替が無い(初回)= 違反ノードを外した計画で続行
	}

	void RenderPipeline::Adopt(Build&& build)
	{
		// 所有を計画の実行順に組み替える: 計画に載った既存実体 + 新規実体。載らなかった既存実体は逆順破棄。
		std::vector<Owned> adopted{};
		adopted.reserve(build.plan->order.size());
		for (const RenderPipelinePlan::Entry& entry : build.plan->entries)
		{
			if (!entry.enabled)
			{
				continue;
			}
			bool found{ false };
			for (Owned& owned : _owned)
			{
				if (owned.node.get() == entry.node)
				{
					adopted.push_back(std::move(owned));
					found = true;
					break;
				}
			}
			if (!found)
			{
				for (Owned& owned : build.created)
				{
					if (owned.node.get() == entry.node)
					{
						adopted.push_back(std::move(owned));
						found = true;
						break;
					}
				}
			}
			ZEN_CHECK(found);
		}
		_registryGeneration = RenderPipelineNodeRegistry::Get().Generation();
		_plan = std::move(build.plan);
		std::vector<Owned> old{ std::move(_owned) };
		_owned = std::move(adopted);
		while (!old.empty()) // 計画から外れた旧ノードは逆順破棄(流用されたものは null)
		{
			old.pop_back();
		}
		build.created.clear();
	}

	bool RenderPipeline::HasValidationErrors() const noexcept
	{
		return !_lastErrors.empty();
	}

	IRenderPipelineNode* RenderPipeline::AddNode(std::unique_ptr<IRenderPipelineNode> node)
	{
		ZEN_CHECK(node != nullptr);
		IRenderPipelineNode* const added{ node.get() };
		const StringId instanceId{ node->Name() };
		if (_recipe.Contains(instanceId))
		{
			// 同じ instanceId は 1 つだけ(compile まで行かずに拒否。既存の計画/実体は無傷。同型を複数積むなら Recipe で instanceId を分ける)。
			ZEN_LOG(LogRenderPipeline, Error, u8"[RenderPipeline] AddNode: instanceId '{Id}' は既に構成にあります(重複)。捨てます", node->Name());
			_lastErrors.clear();
			_lastErrors.push_back(std::u8string{ node->Name() } + u8": instanceId が重複しています(同じノードを 2 回積んでいる)");
			return nullptr;
		}
		// 既存実体はそのまま流用、新しい実体を候補に加えて compile。通らなければ Recipe と所有を元へ戻す(transactional)。
		const RenderPipelineRecipe previousRecipe{ _recipe };
		_recipe.Add(RenderPipelineNodeRequest{ instanceId, instanceId });
		_owned.push_back(Owned{ std::move(node), instanceId, /*fromRecipe=*/false });
		Build build{ Compile(/*reuseExisting=*/true) };
		if (!Accept(build))
		{
			_recipe = previousRecipe;
			_owned.pop_back(); // 追加した実体を捨てる(既存の計画/実体は無傷)
			return nullptr;
		}
		Adopt(std::move(build));
		return FindNode(instanceId) == added ? added : nullptr; // 初回(代替なし)で外れた場合は null
	}

	bool RenderPipeline::RebuildWithRecipe(const RenderPipelineRecipe& recipe)
	{
		const RenderPipelineRecipe previousRecipe{ _recipe };
		_recipe = recipe;
		_recipeIsDefault = false;
		if (!Rebuild())
		{
			_recipe = previousRecipe;
			return false;
		}
		return true;
	}

	bool RenderPipeline::Rebuild()
	{
		const RenderPipelineRecipe previousRecipe{ _recipe };
		if (_recipeIsDefault)
		{
			_recipe = DefaultRenderPipelineRecipe(_settings); // 登録簿の Recipe カスタマイザ(プラグインの差し替え)を反映
		}
		for (const Owned& owned : _owned)
		{
			if (!owned.fromRecipe)
			{
				ZEN_LOG(LogRenderPipeline, Warning,
					u8"[RenderPipeline] Rebuild: AddNode で足したノード '{Node}' は登録簿に無いので作り直せません(外れます)",
					owned.node->Name());
				_recipe.Disable(owned.node->Name());
			}
		}
		// 既存実体は流用しない(登録簿の実装が変わっている前提)。新しい実体を全部作ってから差し替える。
		Build build{ Compile(/*reuseExisting=*/false) };
		if (!Accept(build))
		{
			_recipe = previousRecipe;
			return false; // 既存のノード/計画はそのまま(build は破棄)
		}
		Adopt(std::move(build));
		return true;
	}

	IRenderPipelineNode* RenderPipeline::FindNodeByKey(const uint32_t typeKey, const char8_t* id) const noexcept
	{
		for (IRenderPipelineNode* node : _plan->order)
		{
			// 名前ハッシュ一致 + 名前文字列一致(ハッシュ衝突の static_cast を封じる)。同型複数なら実行順で最初。
			if (node->TypeKey() == typeKey && std::strcmp(reinterpret_cast<const char*>(node->Name()), reinterpret_cast<const char*>(id)) == 0)
			{
				return node;
			}
		}
		return nullptr;
	}

	IRenderPipelineNode* RenderPipeline::FindNode(const StringId instanceId) const noexcept
	{
		const RenderPipelinePlan::Entry* entry{ _plan->Find(instanceId) };
		return entry != nullptr && entry->enabled ? entry->node : nullptr;
	}

	const std::vector<IRenderPipelineNode*>& RenderPipeline::Nodes() const noexcept
	{
		return _plan->order;
	}

	RenderBranch RenderPipeline::SelectBranch(const ViewMode viewMode) noexcept
	{
		if (viewMode == ViewMode::Wireframe)
		{
			return RenderBranch::Wireframe;
		}
		return DebugViewValueFromViewMode(viewMode) != 0 ? RenderBranch::DebugView : RenderBranch::Main;
	}

	void RenderPipeline::PrepareScene(RenderGraph& graph, const RenderScene& scene)
	{
		// scene につき**エンジンフレーム** 1 回(複数 view が同じ scene を描いても最初だけ)。フレームの真実は device の
		// フレーム番号。分岐に依らず全ノード(和の実行順)を回す = どの表示モードの viewport が先に描いても準備は同じ。
		const uint64_t frameIndex{ _device.FrameCount() };
		if (!scene.TryBeginFramePrepare(frameIndex))
		{
			return;
		}
		ZEN_PROFILE_ZONE_NAMED("RenderPipeline::PrepareScene");
		RenderScenePrepareContext ctx{ *this, graph, scene, frameIndex };
		for (IRenderPipelineNode* node : _plan->order)
		{
			node->PrepareScene(ctx);
		}
	}

	RGTextureHandle RenderPipeline::Render(RenderGraph& graph, const RenderScene* scene, RenderView& view,
		RenderViewState& state)
	{
		ZEN_PROFILE_ZONE_NAMED("RenderPipeline::Render");
		if (scene != nullptr)
		{
			PrepareScene(graph, *scene);
		}

		// 実行状態は view(state)所有 = 別 state の view は並列に構築できる。計画の配置が変わっていれば bind し直す。
		RenderPipelineExecution& execution{ state.pipelineExecution };
		if (execution.boundLayout != &_plan->layout)
		{
			execution.products.Bind(_plan->layout);
			execution.boundLayout = &_plan->layout;
			execution.skipWarned.clear();
		}
		execution.products.Clear();
		const uint32_t violationsBefore{ execution.products.Violations() };

		// 分岐は view の表示モードで事前に確定する(不要なノードは Prepare も呼ばない)。
		const RenderBranch branch{ SelectBranch(view.Settings().viewMode) };
		RenderPipelineContext ctx{ *this, execution.products, graph, scene, view, state, branch, _device.FrameCount() };

		// HDR シーンカラー(リニア)。ライティング/スカイはここへ書き、最終段のトーンマップで LDR 化する。
		// TODO: R11G11B10_Float(帯域=RGBA8)への切り替えを検証する(α不要か・暗部バンディング・プリエクスポージャ要否)。
		rhi::TextureDesc colorDesc{};
		colorDesc.width = ctx.width;
		colorDesc.height = ctx.height;
		colorDesc.format = kSceneColorHdrFormat; // 単一定義(半透明 forward PSO とターゲット契約を共有)
		colorDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
		ctx.viewportColor = graph.CreateTexture(u8"SceneColorHdr", colorDesc);

		const std::vector<IRenderPipelineNode*>& nodes{ _plan->Branch(branch) };
		const auto beginNode = [&](IRenderPipelineNode* node, const RenderProductPhase phase) -> const RenderPipelinePlan::Entry*
		{
			const RenderPipelinePlan::Entry* entry{ _plan->Find(node) };
			execution.products.BeginNode(&entry->declaration, phase);
			return entry;
		};

		// 成果不足でノードを飛ばす(フォールバック。警告は view ごとに 1 回)。
		const auto satisfied = [&](const RenderPipelinePlan::Entry& entry, IRenderPipelineNode* node, const RenderProductPhase phase)
		{
			for (const std::vector<StringId>* list : { &entry.declaration.required, &entry.declaration.modifies })
			{
				for (const StringId product : *list)
				{
					// PrepareView では「PrepareView で読む」と宣言した成果だけがゲート対象(BuildGraph 生成の成果はまだ無くて当然)。
					if (phase == RenderProductPhase::ViewPrepare && entry.declaration.ReadPhaseOf(product) != RenderProductPhase::ViewPrepare)
					{
						continue;
					}
					if (!execution.products.Has(product))
					{
						if (execution.skipWarned.insert(entry.declaration.id.GetValue()).second)
						{
							ZEN_LOG(LogRenderPipeline, Warning,
								u8"[RenderPipeline] ノード '{Node}' を飛ばしました: 成果 '{Product}' が生成されていません(producer が実行時に無効)",
								node->Name(), reinterpret_cast<const char8_t*>(product.ToString().data()));
						}
						return false;
					}
				}
			}
			return true;
		};

		// PrepareView: view ごと(活性分岐のノードだけ)。ここで書ける成果は Produces<T>(ViewPrepare)。
		// Requires<T>(ViewPrepare) の成果が揃わないノードは PrepareView も BuildGraph も飛ばす(BuildGraph 側は再判定)。
		for (IRenderPipelineNode* node : nodes)
		{
			const RenderPipelinePlan::Entry* entry{ beginNode(node, RenderProductPhase::ViewPrepare) };
			if (satisfied(*entry, node, RenderProductPhase::ViewPrepare))
			{
				node->PrepareView(ctx);
			}
		}
		// BuildGraph: 計画順。Requires/Modifies の成果が揃っていないノードは飛ばす(フォールバック。警告は view ごとに 1 回)。
		for (IRenderPipelineNode* node : nodes)
		{
			const RenderPipelinePlan::Entry* entry{ beginNode(node, RenderProductPhase::GraphBuild) };
			if (satisfied(*entry, node, RenderProductPhase::GraphBuild))
			{
				node->BuildGraph(ctx);
			}
		}
		execution.products.BeginNode(nullptr);
		const uint32_t violations{ execution.products.Violations() - violationsBefore };
		execution.violations += violations;
		_declarationViolations.fetch_add(violations, std::memory_order_relaxed);

		if (const RGTextureHandle* final{ ctx.TryRead<FinalColorProduct>() }; final != nullptr && final->IsValid())
		{
			return *final;
		}
		// 誰も FinalColor を確定しなかった(Output を外した構成)。HDR をそのまま返す。
		ZEN_LOG(LogRenderPipeline, Warning, u8"[RenderPipeline] FinalColor が確定していません(Output ノード不在?)。SceneColor を返します");
		const RGTextureHandle* sceneColor{ ctx.TryRead<SceneColorProduct>() };
		return sceneColor != nullptr && sceneColor->IsValid() ? *sceneColor : ctx.viewportColor;
	}

	ITemporalJitterProvider::Result RenderPipeline::ResolveTemporalViewSetup(const RenderViewSettings& settings,
		const ITemporalJitterProvider::Request& request) const
	{
		ITemporalJitterProvider::Result result{};
		result.renderScale = 1.0f;
		// 置き換え表示の分岐(Wireframe / バッファ可視化)はテンポラル蓄積もアップスケールも通らないので等倍・ジッタ無し
		// (平均化されない ±0.5px のジッタが細線/エッジの毎フレーム振動として見える)。
		if (SelectBranch(settings.viewMode) != RenderBranch::Main)
		{
			return result;
		}
		// per-view で AA を落とした viewport も同様に等倍・ジッタ無し(TaaNode/アップスケーラが走らない
		// のにジッタだけ入ると、平均化されない振動がそのまま見える)。
		if (!settings.IsShown(ShowFlags::AntiAliasing))
		{
			result.renderScale = request.requestedRenderScale;
			return result;
		}
		result.renderScale = request.requestedRenderScale;
		if (const PathTracerNode* pathTracer{ FindNode<PathTracerNode>() }; pathTracer != nullptr && pathTracer->WouldOverride())
		{
			return result; // PT が全経路を描く = 蓄積が AA を担う。ジッタ注入もアップスケールも止める
		}
		if (const ITemporalJitterProvider* const provider{ Capability<ITemporalJitterProvider>() })
		{
			result = provider->ResolveTemporalSetup(request);
			if (!(result.renderScale > 0.0f) || result.renderScale > 1.0f)
			{
				result.renderScale = request.requestedRenderScale;
			}
		}
		return result;
	}

	void RenderPipeline::RequestPick(uint32_t x, uint32_t y)
	{
		if (IPickingServices* const picking{ Capability<IPickingServices>() }) // editorOverlays 無効のパイプラインは no-op
		{
			picking->RequestPick(x, y);
		}
	}

	bool RenderPipeline::TryConsumePick(uint64_t currentFrameIndex, uint32_t& outPickingId)
	{
		IPickingServices* const picking{ Capability<IPickingServices>() };
		return picking != nullptr && picking->TryConsumePick(currentFrameIndex, outPickingId);
	}
}
