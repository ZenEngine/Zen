#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/ViewState.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderPhaseStats.h>
#include <ZnRhi/Rhi.h> // Device::FrameCount(PrepareScene のフレーム境界)
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Profiling/Profiler.h>
#include "Pipeline/PipelineCommon.h"
#include "Pipeline/PipelineSteps.h"
#include "Pipeline/FrameBlackboardTypes.h"
#include "Pipeline/Renderers/DebugSpheresRenderer.h"
#include "Pipeline/Renderers/EditorHudRenderer.h"
#include "Pipeline/Renderers/GBufferRenderer.h"
#include "Pipeline/Renderers/HairRenderer.h"
#include "Pipeline/Renderers/LightingRenderer.h"
#include "Editor/PickingPass.h"
#include "Pipeline/Renderers/PostProcessRenderer.h"
#include "Pipeline/Renderers/SceneOverlayRenderer.h"
#include "Pipeline/Renderers/ShadowRenderer.h"
#include "Pipeline/Renderers/SkyRenderer.h"
#include "Pipeline/Renderers/WaterRenderer.h"
#include "Debug/DebugViewPass.h"
#include "Debug/WireframePass.h"
#include "GBuffer/DecalPass.h"
#include "Hair/HairDensityPass.h"
#include "Hair/HairSunShadowPass.h"
#include "Lighting/ReflectionsPass.h"
#include "Lighting/SSAOPass.h"
#include "Lighting/CircularOccluderAoPass.h"
#include "Lighting/SsrPass.h"
#include "Lighting/SubsurfaceScatteringPass.h"
#include "Post/AutoExposurePass.h"
#include "Post/FxaaPass.h"
#include "Post/LocalExposurePass.h"
#include "Post/ResamplePass.h"
#include "Post/TaaPass.h"
#include "Post/TemporalAntiAliasingPass.h"
#include "Post/TonemapPass.h"
#include "Post/VelocityPass.h"
#include "RayTracing/PathTracerPass.h"
#include "Sky/VolumetricFogPass.h"
#include "Translucency/TranslucentPass.h" // kSceneColorHdrFormat

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogRenderPipeline, Info, All);

	RenderFrame::RenderFrame(const RenderPipelineDesc& settings_, RenderGraph& graph_,
		const RenderScene* scene_, RenderView& view_, ViewState& state_, const RenderBranch branch_, const uint64_t frameIndex_)
		: settings{ settings_ }
		, graph{ graph_ }
		, scene{ scene_ }
		, view{ view_ }
		, state{ state_ }
		, meshletScene{ scene_ != nullptr ? &scene_->GetMeshletScene() : nullptr } // シーン寿命(RenderScene 所有)
		, width{ view_.GetWidth() }
		, height{ view_.GetHeight() }
		, outputWidth{ view_.GetOutputWidth() }
		, outputHeight{ view_.GetOutputHeight() }
		, branch{ branch_ }
		, frameIndex{ frameIndex_ }
		, blackboard{ graph_ }
	{
	}

	namespace
	{
		template<class T>
		[[nodiscard]] std::unique_ptr<T> MakePass(const RenderPipelineBuildContext& context)
		{
			return std::make_unique<T>(context.device, context.shaders, context.psoCache);
		}
	}

	/**
	* RenderPipeline の持ち物(公開ヘッダに Renderer 内部の型を出さないための実装側の入れ物)。
	* パス(XxxPass)と、持ち物があるのでクラスになっているステップ(Pipeline/Renderers の XxxRenderer)。
	* 並びはおおよその実行順で、破棄はその逆順(後段が前段の所有物を参照し得る)。実行順そのものは下の Render。
	*
	* null になり得るのは次だけ(生成時の RenderPipelineDesc で決まる。それ以外は必ず有効):
	*  - pickingPass / editorHud    : editorOverlays = false(ゲーム view)
	*  - ssrPass / reflectionsPass  : enableSsr = false(テンポラルが不向きな view)
	*  - localExposurePass          : enableLocalExposure = false(アセットを見る view)
	*/
	struct RenderPipeline::Impl final
	{
		explicit Impl(const RenderPipelineBuildContext& context);

		// ---- G-Buffer まで ----
		std::unique_ptr<WireframePass> wireframePass;
		std::unique_ptr<GBufferRenderer> gbuffer;
		std::unique_ptr<ShadowRenderer> shadow;
		std::unique_ptr<DecalPass> decalPass;
		std::unique_ptr<VelocityPass> velocityPass;
		std::unique_ptr<SSAOPass> ssaoPass;
		std::unique_ptr<CircularOccluderAoPass> occluderAoPass; // r.SSAO.Method 1(PSO は起動時に作っておく)
		std::unique_ptr<PickingPass> pickingPass;                  // null 可

		// ---- ライティング ----
		std::unique_ptr<HairSunShadowPass> hairSunShadowPass;
		std::unique_ptr<HairDensityPass> hairDensityPass;           // グルームごとに 1 回だけ(剛体 = ローカル空間で不変)
		std::unique_ptr<SsrPass> ssrPass;                          // null 可
		std::unique_ptr<ReflectionsPass> reflectionsPass;          // null 可
		std::unique_ptr<LightingRenderer> lighting;
		std::unique_ptr<SubsurfaceScatteringPass> subsurfacePass;
		std::unique_ptr<PathTracerPass> pathTracerPass;

		// ---- 空・フォグ・半透明 ----
		std::unique_ptr<SkyRenderer> sky;
		std::unique_ptr<VolumetricFogPass> volumetricFogPass;
		std::unique_ptr<HairRenderer> hair;
		std::unique_ptr<WaterRenderer> water;
		std::unique_ptr<TranslucentPass> translucentPass;
		std::unique_ptr<DebugSpheresRenderer> debugSpheres;

		// ---- AA・ポスト・出力 ----
		std::unique_ptr<TaaPass> legacyTaaPass;                    // r.TAA.Method 0
		std::unique_ptr<TemporalAntiAliasingPass> taaPass;         // r.TAA.Method 1(既定)
		std::unique_ptr<PostProcessRenderer> postProcess;
		std::unique_ptr<AutoExposurePass> autoExposurePass;
		std::unique_ptr<LocalExposurePass> localExposurePass;      // null 可
		std::unique_ptr<ResamplePass> resamplePass;
		std::unique_ptr<DebugViewPass> debugViewPass;
		std::unique_ptr<TonemapPass> tonemapPass;
		std::unique_ptr<FxaaPass> fxaaPass;
		std::unique_ptr<SceneOverlayRenderer> sceneOverlay;
		std::unique_ptr<EditorHudRenderer> editorHud;              // null 可
	};

	RenderPipeline::Impl::Impl(const RenderPipelineBuildContext& context)
		: wireframePass{ MakePass<WireframePass>(context) }
		, gbuffer{ std::make_unique<GBufferRenderer>(context) }
		, shadow{ std::make_unique<ShadowRenderer>(context) }
		, decalPass{ MakePass<DecalPass>(context) }
		, velocityPass{ MakePass<VelocityPass>(context) }
		, ssaoPass{ MakePass<SSAOPass>(context) }
		, occluderAoPass{ MakePass<CircularOccluderAoPass>(context) }
		// ゲーム view はピッキングとエディタ HUD(選択アウトライン/ギズモ/軸ナビ/統計)を持たない。
		, pickingPass{ context.settings.editorOverlays ? MakePass<PickingPass>(context) : nullptr }
		, hairSunShadowPass{ MakePass<HairSunShadowPass>(context) }
		, hairDensityPass{ MakePass<HairDensityPass>(context) }
		// SSR / 反射の層はテンポラル(前フレームの最終 HDR + 履歴)。静的なアセットプレビュー等には積まない。
		, ssrPass{ context.settings.enableSsr ? MakePass<SsrPass>(context) : nullptr }
		, reflectionsPass{ context.settings.enableSsr ? MakePass<ReflectionsPass>(context) : nullptr }
		, lighting{ std::make_unique<LightingRenderer>(context) }
		, subsurfacePass{ MakePass<SubsurfaceScatteringPass>(context) }
		, pathTracerPass{ MakePass<PathTracerPass>(context) } // DXR 非対応なら内部で無効化
		, sky{ std::make_unique<SkyRenderer>(context) }
		, volumetricFogPass{ MakePass<VolumetricFogPass>(context) }
		, hair{ std::make_unique<HairRenderer>(context) }
		, water{ std::make_unique<WaterRenderer>(context) }
		, translucentPass{ std::make_unique<TranslucentPass>(context.device) }
		, debugSpheres{ std::make_unique<DebugSpheresRenderer>(context) }
		, legacyTaaPass{ MakePass<TaaPass>(context) }
		, taaPass{ MakePass<TemporalAntiAliasingPass>(context) }
		, postProcess{ std::make_unique<PostProcessRenderer>(context) }
		, autoExposurePass{ MakePass<AutoExposurePass>(context) }
		// アセットを見る view(プレビュー / サムネイル)は明るさを局所的に変えない(Volume が効いても積まない)。
		, localExposurePass{ context.settings.enableLocalExposure ? MakePass<LocalExposurePass>(context) : nullptr }
		, resamplePass{ MakePass<ResamplePass>(context) }
		, debugViewPass{ MakePass<DebugViewPass>(context) }
		, tonemapPass{ MakePass<TonemapPass>(context) }
		, fxaaPass{ MakePass<FxaaPass>(context) }
		, sceneOverlay{ std::make_unique<SceneOverlayRenderer>(context) }
		, editorHud{ context.settings.editorOverlays ? std::make_unique<EditorHudRenderer>(context) : nullptr }
	{
	}

	RenderPipeline::RenderPipeline(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache,
		const RenderPipelineDesc& settings)
		: _device{ device }
		, _shaders{ shaders }
		, _psoCache{ psoCache }
		, _settings{ settings }
	{
		const RenderPipelineBuildContext context{ _device, _shaders, _psoCache, _settings };
		_impl = std::make_unique<Impl>(context);
		_temporalUpscaler = CreateTemporalUpscaler(context);
		_temporalUpscalerGeneration = TemporalUpscalerGeneration();
	}

	RenderPipeline::~RenderPipeline()
	{
		_temporalUpscaler.reset();
		_impl.reset();
	}

	void RenderPipeline::RecreateTemporalUpscaler()
	{
		_temporalUpscaler.reset(); // 先に壊す(SDK のコンテキストを 2 つ同時に持たない)
		const RenderPipelineBuildContext context{ _device, _shaders, _psoCache, _settings };
		_temporalUpscaler = CreateTemporalUpscaler(context);
		_temporalUpscalerGeneration = TemporalUpscalerGeneration();
	}

	RenderBranch RenderPipeline::SelectBranch(const ViewMode viewMode) noexcept
	{
		if (viewMode == ViewMode::Wireframe)
		{
			return RenderBranch::Wireframe;
		}
		return DebugViewValueFromViewMode(viewMode) != 0 ? RenderBranch::DebugView : RenderBranch::Main;
	}

	void RenderPipeline::PrepareScene(RenderGraph& graph, const RenderScene& scene, const bool pathTracerDemand)
	{
		// scene につき**エンジンフレーム** 1 回(複数 view が同じ scene を描いても最初だけ)。フレームの真実は device の
		// フレーム番号。view の分岐に依らない = どの表示モードの viewport が先に描いても準備は同じ。
		const uint64_t frameIndex{ _device.FrameCount() };
		if (!scene.TryBeginFramePrepare(frameIndex))
		{
			return;
		}
		ZEN_PROFILE_ZONE_NAMED("RenderPipeline::PrepareScene");
		const RenderPhaseScope phaseScope{ RenderPhaseZone::PrepareScene }; // stats.RenderPhases
		RenderScenePrepareContext ctx{ graph, scene, frameIndex, pathTracerDemand };
		PrepareSceneResources(ctx);           // マテリアルバッファの転送・肌プロファイルの表・コンピュートスキニング
		PrepareRayTracingScene(ctx, _device); // RT シーン(BLAS refit はスキニングの後)・プローブボリューム GI のベイク
	}

	RGTextureHandle RenderPipeline::Render(RenderGraph& graph, const RenderScene* scene, RenderView& view,
		ViewState& state, RGTextureHandle* const outHdrOutputColor, RenderPipelineDebugOutputs* const outDebug)
	{
		if (outHdrOutputColor != nullptr)
		{
			*outHdrOutputColor = RGTextureHandle{};
		}
		ZEN_PROFILE_ZONE_NAMED("RenderPipeline::Render");
		if (scene != nullptr)
		{
			// パストレーサの需要 = この view か、同じ scene を描く他の view(結線層がフレームの入力から求めて view に載せる)。
			PrepareScene(graph, *scene, view.GetSettings().pathTracing || view.HasScenePathTracerDemand());
		}
		// stats.RenderPhases: ここから関数の終わりまで = この view の準備とグラフの構築(scene の準備を除く)。
		const RenderPhaseScope viewBuildPhase{ RenderPhaseZone::ViewBuild };

		// 分岐は view の表示モードで先に確定する(不要な段は準備も呼ばない)。
		const RenderBranch branch{ SelectBranch(view.GetSettings().viewMode) };
		const Impl& p{ *_impl };
		RenderFrame frame{ _settings, graph, scene, view, state, branch, _device.FrameCount() };

		// HDR シーンカラー(リニア)。ライティング/スカイはここへ書き、最終段のトーンマップで LDR 化する。
		// TODO: R11G11B10_Float(帯域=RGBA8)への切り替えを検証する(α不要か・暗部バンディング・プリエクスポージャ要否)。
		rhi::TextureDesc colorDesc{};
		colorDesc.width = frame.width;
		colorDesc.height = frame.height;
		colorDesc.format = kSceneColorHdrFormat; // 単一定義(半透明 forward PSO とターゲット契約を共有)
		colorDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
		frame.viewportColor = graph.CreateTexture(u8"SceneColorHdr", colorDesc);

		FrameLocalExposure localExposure{}; // 診断出力にも載せるので関数の頭で宣言する
		// 最終出力が確定しているか(確定する段 = AddWireframe / AddDebugView / AddTonemap)。
		const auto hasFinalColor = [&frame]() -> bool
		{
			const FrameFinalOutput* const finalOutput{ frame.blackboard.TryGet<FrameFinalOutput>() };
			return finalOutput != nullptr && finalOutput->color.IsValid();
		};
		const auto finish = [&]() -> RGTextureHandle
		{
			// 分岐によっては作る段が走っていない(ワイヤフレームは sceneColor を作らない 等)ので TryGet。
			const FrameSceneColor* const sceneColor{ frame.blackboard.TryGet<FrameSceneColor>() };
			const FrameFinalOutput* const finalOutput{ frame.blackboard.TryGet<FrameFinalOutput>() };
			if (outDebug != nullptr)
			{
				outDebug->branch = branch;
				outDebug->sceneColor = sceneColor != nullptr ? sceneColor->color : RGTextureHandle{};
				outDebug->localExposure = localExposure.IsValid();
			}
			if (finalOutput != nullptr && finalOutput->color.IsValid())
			{
				if (outHdrOutputColor != nullptr)
				{
					*outHdrOutputColor = finalOutput->hdrColor;
				}
				return finalOutput->color;
			}
			// 誰も finalColor を確定しなかった(バッファ可視化の分岐で可視化モードが 0 だった等)。HDR をそのまま返す。
			ZEN_LOG(LogRenderPipeline, Warning, u8"[RenderPipeline] finalColor が確定していません。sceneColor を返します");
			return sceneColor != nullptr && sceneColor->color.IsValid() ? sceneColor->color : frame.viewportColor;
		};

		// ============================================================================================
		// view の準備(グラフへ積む前。view 依存の入力供給と永続履歴の準備)
		// ============================================================================================
		PrepareViewFeatures(frame);                    // → FrameSunTransmittance。地形 LOD 等のカメラ依存の feature 更新
		FrameFogVolume fogVolume{};
		if (branch != RenderBranch::Wireframe)
		{
			fogVolume = PrepareVolumetricFog(frame, *p.volumetricFogPass); // 永続の積分ボリューム(水が同じフレームの値を読む)
			p.water->PrepareView(frame, fogVolume);    // 海洋 / 川の view 依存の更新
		}

		// ============================================================================================
		// グラフの構築。**この並びが実行順**。
		//  - 「→ FrameXxx」= その段が blackboard に作る(または書き足す)共通の値。sceneColor は以降の各段が順に差し替える。
		//  - ローカル変数 = 作ってすぐ隣が使う値(引数と戻り値で渡す)。
		// ============================================================================================
		// → FrameDrawLists / FrameMeshletShadow(メッシュレット経路の準備に GBuffer / Shadow のパスを借りる)
		CollectDrawLists(frame, p.gbuffer->MeshletCull(), p.shadow->MeshletShadow(), p.gbuffer->Stats());

		// ---- ワイヤフレーム: 線描画でパイプラインを丸ごと置き換える ----
		if (branch == RenderBranch::Wireframe)
		{
			AddWireframe(frame, *p.wireframePass, p.pickingPass.get()); // → FrameFinalOutput::color(+ 線に当てるピッキング)
			if (p.editorHud != nullptr && hasFinalColor())
			{
				p.editorHud->AddPasses(frame);         // 選択アウトライン / ギズモ / 軸ナビ
			}
			return finish();
		}

		// ---- G-Buffer と、それだけを読む段 ----
		p.gbuffer->AddPasses(frame);                   // → FrameGBuffer / FrameMeshletCull
		// シャドウは G-Buffer の深度しか読まないので、色を待つデカール / SSAO より先に積む
		// (VisBuffer リゾルブの async = r.VisBuffer.ResolveAsync がこのラスタと重なる。RenderPipeline.md §2-1-g)。
		p.shadow->AddPasses(frame);                    // → FrameShadowMaps(meshletShadow を書き足す)
		AddDecals(frame, *p.decalPass);                // FrameGBuffer を書き足す(法線を変えるので SSAO より前)
		// Velocity はデカールの後・SSAO / SSR の前。履歴再投影の消費者(SSR / RT 反射・TAA・DOF / MB・外部アップスケーラ)が
		// 全員読める位置。パストレーサが置き換える見込みのフレームは消費者が居ないので積まない。
		AddVelocity(frame, *p.velocityPass, WouldPathTrace(frame.view.GetSettings(), *p.pathTracerPass)); // → FrameVelocity
		// r.SSAO.Async で compute キューへ積むと、後続のグラフィックス作業(Environment 以降)と重なる(RenderPipeline.md §2-1-f)。
		const RGTextureHandle ssao{ AddSsao(frame, *p.ssaoPass, *p.occluderAoPass) };
		p.sky->AddCloudShadowMap(frame);               // → CloudShadowMapOutput
		// SDSM の深度リダクション・スカイライト(IBL)の焼き込み・反射プローブのキャプチャ(シャドウの後)。
		AddEnvironmentCapture(frame, _device, p.lighting->LightingPipeline());

		// ---- 反射の層(従来 SSR か RT 反射のどちらか 1 つ)とピッキング ----
		const ReflectionsMode reflectionsMode{ EffectiveReflectionsMode(frame, _device, p.reflectionsPass.get()) };
		const SsrResult ssr{ p.ssrPass != nullptr ? AddSsr(frame, *p.ssrPass, reflectionsMode) : SsrResult{} };
		if (p.pickingPass != nullptr)
		{
			AddPicking(frame, *p.pickingPass);         // GPU ピッキング(要求 = frame.state.picking があるフレームだけ)
		}

		// ---- ライティングの入力 ----
		frame.blackboard.Create<FrameLightInputs>(ResolveLightInputs(scene)); // Environment の後 = 焼き直した IBL を読む
		ResolveProbeVolume(frame);                     // → FrameProbeVolume(GI のベイクは PrepareRayTracingScene 済み)
		AddHairShadows(frame, _device, *p.hairSunShadowPass, *p.hairDensityPass); // → FrameHairShadowMaps
		const RGTextureHandle rtReflections{ p.reflectionsPass != nullptr
			? AddRtReflections(frame, *p.reflectionsPass, reflectionsMode) : RGTextureHandle{} };

		// ---- ライティング ----
		// → FrameSceneColor::color / FrameSceneColor::depth / ClusteredLightGrid。反射の層は RT 反射があればそれ、無ければ従来 SSR。
		const RGTextureHandle sssDiffuse{ p.lighting->AddPasses(frame, *p.subsurfacePass, ssao,
			rtReflections.IsValid() ? rtReflections : ssr.term) };
		AddSubsurface(frame, *p.subsurfacePass, sssDiffuse); // 肌の拡散をぼかして sceneColor へ戻す
		AddPathTracer(frame, *p.pathTracerPass);       // sceneColor を置き換える(有効時)→ FrameSceneColor::pathTraced

		// ---- 空・フォグ・半透明 ----
		const FrameSkyLuts skyLuts{ p.sky->AddPasses(frame) };
		AddVolumetricFog(frame, _device, *p.volumetricFogPass, fogVolume);
		p.hair->AddPasses(frame);                      // velocity を書き足す
		p.water->AddPasses(frame, skyLuts);            // velocity を書き足す
		AddEffectSimulation(frame, _device);           // 水の後・半透明の前(描画は半透明が Translucent リストから)
		const RGTextureHandle separateTranslucency{ AddTranslucency(frame, *p.translucentPass) };
		p.debugSpheres->AddPasses(frame);              // GI プローブ球(viewport.giprobes)/ ライティング参照球(r.DebugLightingSpheres)

		// ---- テンポラル AA とポストプロセス(内部解像度)----
		if (_temporalUpscaler == nullptr)
		{
			AddTaa(frame, *p.legacyTaaPass, *p.taaPass, *p.velocityPass);
		}
		if (ssr.ran)
		{
			AddSsrColorCapture(frame, *p.ssrPass, ssr);  // 翌フレームの反射ソース(TAA 後・Bloom 前の HDR)
		}
		// DOF → モーションブラー → 分離半透明の合成 → Bloom のピラミッド(合成は AddTonemap。シーンカラーは Bloom を含まない)。
		const FrameBloom bloom{ p.postProcess->AddPasses(frame, *p.velocityPass, separateTranslucency) };
		RGTextureHandle upscaledColor{};
		if (_temporalUpscaler != nullptr && branch == RenderBranch::Main)
		{
			// 外部アップスケーラは標準 TAA の代わり。ポスト(内部解像度で確保する)を済ませてから出力解像度へ再構成する。
			upscaledColor = _temporalUpscaler->AddPasses(frame);
		}

		// ---- 露出・出力解像度・トーンマップ ----
		// 測光は両分岐とも内部解像度の HDR(Bloom を含まない)。アップスケールとバッファ可視化より前。
		const FrameExposure exposure{ AddExposure(frame, *p.autoExposurePass) };
		if (branch == RenderBranch::DebugView)
		{
			DebugViewSources sources{};
			sources.ssao = ssao;
			sources.ssr = ssr.term;
			sources.sssDiffuse = sssDiffuse;
			sources.fogVolume = fogVolume;
			sources.exposure = exposure;
			AddDebugView(frame, *p.debugViewPass, p.gbuffer->Hzb(), sources); // → FrameFinalOutput::color
		}
		else
		{
			if (p.localExposurePass != nullptr)
			{
				localExposure = AddLocalExposure(frame, *p.localExposurePass, exposure);
			}
			// 出力解像度の色 + 深度(内部 == 出力は素通し)。以降の段は解像度で分岐しない。
			const FrameOutputColor outputColor{ AddUpscale(frame, *p.resamplePass, upscaledColor) };
			AddTonemap(frame, *p.tonemapPass, outputColor, exposure, localExposure, bloom); // → FrameFinalOutput::color / FrameFinalOutput::hdrColor
			AddFxaa(frame, *p.fxaaPass);               // r.AA 2 のときだけ
			// 深度を読むオーバーレイ(グリッド / アイコン / デバッグ描画)。深度は出力解像度のもの。
			p.sceneOverlay->AddPasses(frame, outputColor.depth, p.gbuffer->Stats());
		}
		if (p.editorHud != nullptr && hasFinalColor())
		{
			p.editorHud->AddPasses(frame);             // 選択アウトライン / 統計 / ギズモ / 軸ナビ(全分岐共通)
		}
		return finish();
	}

	TemporalViewSetup RenderPipeline::ResolveTemporalViewSetup(const RenderViewSettings& settings,
		const TemporalViewSetupRequest& request) const
	{
		TemporalViewSetup result{};
		result.renderScale = 1.0f;
		// 置き換え表示の分岐(Wireframe / バッファ可視化)はテンポラル蓄積もアップスケールも通らないので等倍・ジッタ無し
		// (平均化されない ±0.5px のジッタが細線/エッジの毎フレーム振動として見える)。
		if (SelectBranch(settings.viewMode) != RenderBranch::Main)
		{
			return result;
		}
		// per-view で AA を落とした viewport も同様に等倍・ジッタ無し(TAA / アップスケーラが走らない
		// のにジッタだけ入ると、平均化されない振動がそのまま見える)。
		if (!settings.IsShown(ShowFlags::AntiAliasing))
		{
			result.renderScale = request.requestedRenderScale;
			return result;
		}
		result.renderScale = request.requestedRenderScale;
		if (WouldPathTrace(settings, *_impl->pathTracerPass))
		{
			return result; // PT が全経路を描く = 蓄積が AA を担う。ジッタ注入もアップスケールも止める
		}
		result = _temporalUpscaler != nullptr
			? _temporalUpscaler->ResolveTemporalSetup(request)
			: ResolveTaaViewSetup(request);
		if (!(result.renderScale > 0.0f) || result.renderScale > 1.0f)
		{
			result.renderScale = request.requestedRenderScale;
		}
		return result;
	}
}
