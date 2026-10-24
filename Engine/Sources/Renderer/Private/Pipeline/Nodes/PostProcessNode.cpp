#include "PostProcessNode.h"
#include <ZnRenderer/PostProcess/PostProcessView.h>
#include "../PipelineCommon.h"
#include "../InternalProducts.h"
#include "GBufferNode.h"
#include "VelocityNode.h"
#include "SsrNode.h"

#include "../../Post/BloomPass.h"
#include "../../Post/DepthOfFieldPass.h"
#include "../../Post/MotionBlurPass.h"
#include "../../Post/VelocityPass.h"
#include "../../Lighting/SsrPass.h"

#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderer/ReflectionProbeFeature.h>
#include <ZnRenderer/RayTracingScene.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnCore/Containers/Span.h>
#include <cstdint>
#include <ZnRenderer/ViewportHistory.h>

namespace zen
{
	void PostProcessNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		builder.Phase(RenderPhase::BeforePostProcess, 10) // Taa(priority 0)の後
			.Requires<SceneColorProduct>().Requires<SceneDepthProduct>().Requires<DrawListsProduct>().Requires<MeshletCullProduct>()
			.Optional<SsrProduct>().Optional<ThinLayerProduct>().Optional<PathTracerStateProduct>()
			.Modifies<SceneColorProduct>().ModifiesIfPresent<VelocityProduct>();
	}

	PostProcessNode::PostProcessNode(const RenderPipelineBuildContext& context)
		: _device{ context.device }
	{
		_bloomPass = std::make_unique<BloomPass>(context.device, context.shaders, context.psoCache);
		_depthOfFieldPass = std::make_unique<DepthOfFieldPass>(context.device, context.shaders, context.psoCache);
		_motionBlurPass = std::make_unique<MotionBlurPass>(context.device, context.shaders, context.psoCache);
	}

	PostProcessNode::~PostProcessNode()
	{

	}

	void PostProcessNode::BuildGraph(RenderFrame& ctx)
	{
		const bool pathTracerActive{ OptionalProduct<PathTracerStateProduct>(ctx).active };
		const DrawListsProduct::Type& drawLists{ ctx.Read<DrawListsProduct>() };
		const MeshletCullProduct::Type& meshletCullProduct{ ctx.Read<MeshletCullProduct>() };
		const RGTextureHandle velocityProduct{ OptionalProduct<VelocityProduct>(ctx) };
		const RGTextureHandle thinLayer{ OptionalProduct<ThinLayerProduct>(ctx) };
		const RGTextureHandle sceneColorIn{ ctx.Read<SceneColorProduct>() };
		const RGTextureHandle sceneDepthIn{ ctx.Read<SceneDepthProduct>() };

		VelocityPass* const velocityPass{ ctx.pipeline.FindNode<VelocityNode>() != nullptr ? &ctx.pipeline.FindNode<VelocityNode>()->Pass() : nullptr };
		SsrPass* const ssrPass{ ctx.pipeline.FindNode<SsrNode>() != nullptr ? &ctx.pipeline.FindNode<SsrNode>()->Pass() : nullptr };

		RenderGraph& graph{ ctx.graph };
		RenderView& view{ ctx.view };
		RGTextureHandle sceneColor{ sceneColorIn };
		const RGTextureHandle sceneDepth{ sceneDepthIn };
		const Span<const DrawPacket> velocityPackets{ drawLists.velocity };
		MeshletVelocityDraw meshletVelocityDraw{ meshletCullProduct.velocityDraw };

		// ---- TAA は TaaNode(直前のノード)。ここは TAA 後の HDR を受け取る。 ----

		// ---- SSR の色履歴(翌フレームの反射ソース): TAA 後・**Bloom 前**の HDR を取る。Bloom 後だと反射に
		//      乗ったブルームが翌フレームの Bloom で再びにじみ、反射面でエネルギーが二重加算される。 ----
		if (ctx.Has<SsrProduct>())
		{
			ssrPass->AddSceneColorCapture(graph, sceneColor, ctx.width, ctx.height, ctx.state.ssrColorHistory);
		}

		// ---- Bloom のピラミッド(r.Bloom.Async): DOF/モーションブラーと**重ねる**ため、DOF 前の HDR から compute キューで先に積む。
		//      入力がボケ前になる(旧: DOF 後 = ボケた輝点にもブルーム)が、しきい値なし低強度合成では差が見えない。
		//      合成は DOF/MB の後(グラフィックスキュー)。r.Bloom.Async 0 で旧配置(DOF 後に一括)へ戻る。 ----
		const BloomParams& bloom{ PostProcessOf(view).Get<BloomParams>() };
		const bool bloomActive{ view.Settings().IsShown(ShowFlags::Bloom) && bloom.IsActive() };
		const bool bloomAsync{ bloomActive && GCVarBloomAsync.Get() != 0 };
		BloomPass::Pyramid bloomPyramid{};
		if (bloomAsync)
		{
			const RenderGraph::AsyncComputeScope asyncScope{ graph, true };
			bloomPyramid = _bloomPass->AddPyramidPasses(graph, sceneColor, view, bloom);
		}

		// ---- DOF(r.DOF)→ モーションブラー(r.MotionBlur): TAA 後・SSR capture 後(反射ソースは鮮明なまま)・
		//      Bloom 合成前。正射影と PT ではスキップ。 ----
		if (!pathTracerActive && !IsOrthographicView(view))
		{
			const RenderViewSettings& viewSettings{ view.Settings() };
			const PostProcessSnapshot& pp{ PostProcessOf(view) };
			// 値は解決済み(開発用 CVar = r.DOF / r.DOF.Scatter 等も同期点で畳み込み済み = ApplyDevelopmentPostProcessOverrides)。
			// ここは per-view のショーフラグ AND IsActive() だけ。フラグを落とした viewport では強制 On でも積まない。
			const DepthOfFieldParams& dof{ pp.Get<DepthOfFieldParams>() };
			if (viewSettings.IsShown(ShowFlags::DepthOfField) && dof.IsActive() && _depthOfFieldPass != nullptr)
			{
				DepthOfFieldInputs inputs{};
				inputs.sceneColor = sceneColor;
				inputs.sceneDepth = sceneDepth;
				inputs.thinLayer = thinLayer;
				inputs.velocity = velocityProduct; // 無効ならカメラ再投影のみ(TAA Off 時)
				if (GCVarDofTemporal.Get() != 0)
				{
					inputs.farHistory = &ctx.state.dofFarHistory;
					inputs.nearHistory = &ctx.state.dofNearHistory;
				}
				sceneColor = _depthOfFieldPass->AddPasses(graph, inputs, dof, view, GCVarDofDebugView.Get() != 0);
					}
			const MotionBlurParams& motionBlur{ pp.Get<MotionBlurParams>() };
			if (viewSettings.IsShown(ShowFlags::MotionBlur) && motionBlur.IsActive() && _motionBlurPass != nullptr)
			{
				if (!velocityProduct.IsValid())
				{
					ctx.Write<VelocityProduct>(velocityPass->AddPass(graph, sceneDepth, velocityPackets, view,
						meshletVelocityDraw.capacity > 0 ? &meshletVelocityDraw : nullptr));
				}
				MotionBlurInputs inputs{};
				inputs.sceneColor = sceneColor;
				inputs.sceneDepth = sceneDepth;
				inputs.velocity = velocityProduct;
				sceneColor = _motionBlurPass->AddPasses(graph, inputs, motionBlur, view, GCVarMotionBlurDebugView.Get() != 0);
					}
		}

		// ---- Bloom: TAA 後(テンポラルに安定した HDR)へ。トーンマップ前=線形色。r.Bloom 0 は解決側で strength 0 に畳み込み済み。 ----
		// 自動露出は bloom 合成後を計測する(strength≈4% の一様加算なので実害なし)。
		if (bloomAsync)
		{
			sceneColor = _bloomPass->AddCompositePass(graph, sceneColor, bloomPyramid, view, bloom); // ピラミッドは上で async 済み
		}
		else if (bloomActive)
		{
			sceneColor = _bloomPass->AddPass(graph, sceneColor, view, bloom);
		}
		ctx.Write<SceneColorProduct>(sceneColor);
	}

}
