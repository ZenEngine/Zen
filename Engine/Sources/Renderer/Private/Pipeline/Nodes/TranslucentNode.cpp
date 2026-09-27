#include "TranslucentNode.h"
#include "../PipelineCommon.h"
#include "../InternalProducts.h"

#include "../../Translucency/TranslucentPass.h"

#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>

namespace zen
{
	void TranslucentNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		builder.Phase(RenderPhase::BeforeTransparents, 20)
			.Requires<DrawListsProduct>().Requires<SceneColorProduct>().Requires<SceneDepthProduct>().Optional<PathTracerStateProduct>()
			// ライティングを受ける粒(Renderer.Lit)の照明資源(無ければ無効 index のまま = 太陽 / 影 / ライトの項が落ちる)。
			.Optional<ShadowMapsProduct>().Optional<LightInputsProduct>().Optional<ClusterGridProduct>().Optional<CloudShadowProduct>()
			.Optional<SunTransmittanceProduct>()
			.Modifies<SceneColorProduct>();
	}

	TranslucentNode::TranslucentNode(const RenderPipelineBuildContext& context)
		: _device{ context.device }
	{
		_translucentPass = std::make_unique<TranslucentPass>(context.device);
	}

	TranslucentNode::~TranslucentNode()
	{

	}

	void TranslucentNode::BuildGraph(RenderFrame& ctx)
	{
		const DrawListsProduct::Type& drawLists{ ctx.Read<DrawListsProduct>() };
		const bool pathTracerActive{ OptionalProduct<PathTracerStateProduct>(ctx).active };
		const RGTextureHandle sceneColorIn{ ctx.Read<SceneColorProduct>() };
		const RGTextureHandle sceneDepthIn{ ctx.Read<SceneDepthProduct>() };

		// PT 有効時はスキップ(PT が全経路を描く。ラスタの半透明を上乗せすると二重になる)。
		if (pathTracerActive || drawLists.translucent.empty())
		{
			return;
		}
		const ShadowMapsProduct::Type shadowMaps{ OptionalProduct<ShadowMapsProduct>(ctx) };
		const LightInputsProduct::Type lightInputs{ OptionalProduct<LightInputsProduct>(ctx) };
		TranslucentLightingInputs lighting{};
		lighting.sun = shadowMaps.sun;
		lighting.local = shadowMaps.local;
		lighting.cloudShadow = OptionalProduct<CloudShadowProduct>(ctx);
		lighting.clusterGrid = OptionalProduct<ClusterGridProduct>(ctx);
		lighting.pointLights = lightInputs.pointLights;
		lighting.spotLights = lightInputs.spotLights;
		lighting.directionalLights = lightInputs.directionalLights;
		lighting.skyIrradianceShSrv = lightInputs.skyIrradianceShSrv;
		lighting.sunTransmittance = OptionalProduct<SunTransmittanceProduct>(ctx).camera;
		if (shadowMaps.csmRenderer != nullptr && shadowMaps.localRenderer != nullptr)
		{
			lighting.shadowParams = MakeShadowLightingParams(*shadowMaps.csmRenderer, *shadowMaps.localRenderer, 0u);
		}
		ctx.Write<SceneColorProduct>(_translucentPass->AddPass(ctx.graph, sceneColorIn, sceneDepthIn, ctx.view, drawLists.translucent, lighting));
	}

}
