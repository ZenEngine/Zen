#include "EffectNode.h"
#include "../PipelineCommon.h"
#include "../InternalProducts.h"

#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>
#include <ZnRenderer/PostProcess/PostProcessView.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/ViewportHistory.h> // ctx.state.autoExposure(常駐の露出状態)
#include <ZnRenderer/EffectFeature.h>
#include <ZnRenderer/RiverFeature.h> // 水面変位バッファ(River.md §11)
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
			.Optional<ShadowMapsProduct>().Optional<LightInputsProduct>().Optional<ClusterGridProduct>().Optional<CloudShadowProduct>().Optional<HairShadowMapsProduct>()
			.Optional<SunTransmittanceProduct>().Optional<ProbeBakeProduct>() /* GI プローブボリューム(半透明の環境光。LitTranslucency.md §2.5) */;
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

		// 水面変位パーティクル(River.md §11): シミュレーションの直後に、カメラ中心の窓へ描く。水パス(Water 10)はこのノード(15)
		// より前 = 次のフレームの水パスが読む(窓も一緒に渡すので 1 フレーム遅れでも位置はずれない)。
		RiverFeature& river{ ctx.scene->GetRiverFeature() };
		if (!river.IsEmpty() && river.IsEnabled() && effects.HasWaterDisplacement())
		{
			const Vector3f camera{ ctx.view.CameraPosition() };
			const WaterDisplacementWindow window{ WaterDisplacementWindow::Around(camera.GetX(), camera.GetZ()) };
			const rhi::TextureHandle texture{ river.AcquireDisplacementTarget() };
			if (texture.IsValid())
			{
				constexpr rhi::PipelineAccess kReadByWater{ rhi::PipelineAccess::SrvPixel | rhi::PipelineAccess::SrvNonPixel };
				const RGTextureHandle target{ ctx.graph.ImportTexture(u8"WaterDisplacement", texture, _device.GetTextureDesc(texture),
					river.DisplacementAccess(), kReadByWater) };
				river.DisplacementAccess() = kReadByWater;
				effects.AddWaterDisplacementPass(ctx.graph, target, window);
				river.SetDisplacementWindow(window, true);
			}
		}
		else
		{
			river.SetDisplacementWindow(WaterDisplacementWindow{}, false);
		}

		// スプライトの色は表示基準 = 露出で割り戻す。自動露出は後段の Exposure ノードが進めるので、ここでは常駐の
		// 状態バッファの SRV を渡すだけ(= 1 フレーム前の値。DebugSpheres と同じ)。Manual view はその設定値。
		const ExposureParams& exposureSettings{ PostProcessOf(ctx.view).Get<ExposureParams>() };
		const float manualExposure{ exposureSettings.mode == ExposureMode::Manual ? exposureSettings.ManualExposure() : 1.0f };
		const uint32_t exposureStateSrv{ ctx.state.autoExposure.exposure.IsValid()
			? _device.GetSrvIndex(ctx.state.autoExposure.exposure) : rhi::InvalidBindlessIndex };
		effects.SetViewExposure(ctx.view.ViewId(), exposureStateSrv, manualExposure);
	}
}
