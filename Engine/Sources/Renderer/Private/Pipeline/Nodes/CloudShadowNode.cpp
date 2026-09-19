#include "CloudShadowNode.h"
#include "../PipelineCommon.h"
#include "../InternalProducts.h"
#include "SkyNode.h"

#include "../../Sky/VolumetricCloudsPass.h"

#include <ZnRenderer/Pipeline/RenderPipelineContext.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/GpuSkyAtmosphere.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>

namespace zen
{
	void CloudShadowNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		builder.Phase(RenderPhase::BeforeShadows, 10).Produces<CloudShadowProduct>();
	}

	CloudShadowNode::CloudShadowNode(const RenderPipelineBuildContext& context)
		: _device{ context.device }
	{

	}

	CloudShadowNode::~CloudShadowNode()
	{

	}

	void CloudShadowNode::BuildGraph(RenderPipelineContext& ctx)
	{

		SkyNode* const skyStage{ ctx.pipeline.FindNode<SkyNode>() };
		if (skyStage == nullptr)
		{
			return;
		}
		VolumetricCloudsPass* const cloudsPass{ ctx.pipeline.FindNode<SkyNode>() != nullptr ? &ctx.pipeline.FindNode<SkyNode>()->Clouds() : nullptr };
		const bool environmentBackground{ ctx.pipeline.Settings().environmentBackground };

		const RenderScene* const scene{ ctx.scene };
		if (GCVarVolumetricClouds.Get() != 1 || !ctx.view.Settings().IsShown(ShowFlags::VolumetricClouds)
			|| !skyStage->SceneWantsVolumetricClouds(scene)
			|| !environmentBackground || !ctx.view.Settings().showEnvironmentBackground)
		{
			return;
		}
		const SkyAtmosphereParams defaultSkyParams{};
		const SkyAtmosphereParams& skyParams{ scene != nullptr
			? scene->GetSkyAtmosphereFeature().Parameters() : defaultSkyParams };
		skyStage->ApplySceneCloudParams(scene);
		ctx.Write<CloudShadowProduct>(cloudsPass->AddShadowMapPass(ctx.graph, skyParams,
			scene != nullptr ? &scene->GetDirectionalLightFeature() : nullptr, ctx.view));
	}

}
