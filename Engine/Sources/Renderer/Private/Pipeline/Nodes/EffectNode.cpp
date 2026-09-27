#include "EffectNode.h"
#include "../PipelineCommon.h"
#include "../InternalProducts.h"

#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>
#include <ZnRenderer/PostProcess/PostProcessView.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/ViewportHistory.h> // ctx.state.autoExposure(常駐の露出状態)
#include <ZnRenderer/EffectFeature.h>
#include "../../Translucency/TranslucentPass.h" // TranslucentLightingInputs / GatherTranslucentLightingInputs
#include <ZnRhi/Rhi.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>

namespace zen
{
	void EffectNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		builder.Phase(RenderPhase::BeforeTransparents, 15).Requires<SceneDepthProduct>() // Water(10)の後・Translucent(20)の前
			// 粒ごとの照明(Renderer.Lighting = PerParticle)の照明資源(無ければ無効 index のまま)。
			.Optional<ShadowMapsProduct>().Optional<LightInputsProduct>().Optional<ClusterGridProduct>().Optional<CloudShadowProduct>()
			.Optional<SunTransmittanceProduct>();
	}

	EffectNode::EffectNode(const RenderPipelineBuildContext& context)
		: _device{ context.device }
	{
	}

	EffectNode::~EffectNode()
	{
	}

	void EffectNode::BuildGraph(RenderFrame& ctx)
	{
		if (ctx.scene == nullptr)
		{
			return;
		}
		EffectFeature& effects{ ctx.scene->GetEffectFeature() };
		const TranslucentLightingInputs lighting{ GatherTranslucentLightingInputs(ctx) };
		effects.AddSimulationPasses(ctx.graph, ctx.view, ctx.Read<SceneDepthProduct>(), ctx.frameIndex, &lighting);

		// スプライトの色は表示基準 = 露出で割り戻す。自動露出は後段の Exposure ノードが進めるので、ここでは常駐の
		// 状態バッファの SRV を渡すだけ(= 1 フレーム前の値。DebugSpheres と同じ)。Manual view はその設定値。
		const ExposureParams& exposureSettings{ PostProcessOf(ctx.view).Get<ExposureParams>() };
		const float manualExposure{ exposureSettings.mode == ExposureMode::Manual ? exposureSettings.ManualExposure() : 1.0f };
		const uint32_t exposureStateSrv{ ctx.state.autoExposure.exposure.IsValid()
			? _device.GetSrvIndex(ctx.state.autoExposure.exposure) : rhi::InvalidBindlessIndex };
		effects.SetViewExposure(ctx.view.ViewId(), exposureStateSrv, manualExposure);
	}
}
