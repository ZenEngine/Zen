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

#include <ZnRenderer/Pipeline/RenderPipelineContext.h>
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
#include <ZnRenderer/RenderViewState.h>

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

	void PostProcessNode::BuildGraph(RenderPipelineContext& ctx)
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

		// ---- DOF(r.DOF)→ モーションブラー(r.MotionBlur): TAA 後・SSR capture 後(反射ソースは鮮明なまま)・
		//      Bloom 前(ボケた輝点にもブルームが乗る)。正射影と PT ではスキップ。 ----
		if (!pathTracerActive && !IsOrthographicView(view))
		{
			const RenderViewSettings& viewSettings{ view.Settings() };
			const PostProcessSnapshot& pp{ PostProcessOf(view) };
			DepthOfFieldParams dof{ pp.Get<DepthOfFieldParams>() };
			const int32_t dofMode{ GCVarDof.Get() };
			if (dofMode == 2)
			{
				dof.enabled = true;
				dof.focusDistance = GCVarDofFocusDistance.Get();
				dof.fStop = GCVarDofFStop.Get();
				dof.focalLengthMm = GCVarDofFocalLength.Get();
			}
			// per-view のショーフラグ AND グローバル CVar。フラグを落とした viewport では
			// r.DOF 2(強制 On)でも積まない = 「この窓だけ切る」が常に効く。
			if (viewSettings.IsShown(ShowFlags::DepthOfField)
				&& dofMode != 0 && dof.IsActive() && _depthOfFieldPass != nullptr)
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
				if (GCVarDofScatter.Get() == 0)
				{
					dof.scatterThreshold = 0.0f;
				}
				sceneColor = _depthOfFieldPass->AddPasses(graph, inputs, dof, view, GCVarDofDebugView.Get() != 0);
					}
			MotionBlurParams motionBlur{ pp.Get<MotionBlurParams>() };
			const int32_t mbMode{ GCVarMotionBlur.Get() };
			if (mbMode == 2)
			{
				motionBlur.enabled = true;
				motionBlur.shutterFraction = GCVarMotionBlurShutter.Get();
			}
			if (viewSettings.IsShown(ShowFlags::MotionBlur)
				&& mbMode != 0 && motionBlur.IsActive() && _motionBlurPass != nullptr)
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

		// ---- Bloom(r.Bloom): TAA 後(テンポラルに安定した HDR)へ。トーンマップ前=線形色。 ----
		// 自動露出は bloom 合成後を計測する(strength≈4% の一様加算なので実害なし)。
		const BloomParams& bloom{ PostProcessOf(view).Get<BloomParams>() };
		if (GCVarBloom.Get() != 0 && view.Settings().IsShown(ShowFlags::Bloom) && bloom.IsActive())
		{
			sceneColor = _bloomPass->AddPass(graph, sceneColor, view, bloom);
			}
		ctx.Write<SceneColorProduct>(sceneColor);
	}

}
