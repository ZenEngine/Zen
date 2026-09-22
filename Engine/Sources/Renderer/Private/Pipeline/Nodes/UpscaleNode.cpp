#include "UpscaleNode.h"
#include "../PipelineCommon.h"

#include "../../Post/ResamplePass.h"

#include <ZnRenderer/Pipeline/RenderPipelineContext.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>

namespace zen
{
	void UpscaleNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		builder.Phase(RenderPhase::AfterPostProcess, 100).Branches(RenderBranchMask::Main)
			.Requires<SceneColorProduct>().Requires<SceneDepthProduct>().Optional<UpscaledColorProduct>()
			.Modifies<SceneColorProduct>().Modifies<SceneDepthProduct>();
	}

	UpscaleNode::UpscaleNode(const RenderPipelineBuildContext& context)
	{
		_resamplePass = std::make_unique<ResamplePass>(context.device, context.shaders, context.psoCache);
	}

	UpscaleNode::~UpscaleNode()
	{

	}

	void UpscaleNode::BuildGraph(RenderPipelineContext& ctx)
	{
		const uint32_t width{ ctx.outputWidth };
		const uint32_t height{ ctx.outputHeight };
		if (ctx.width == width && ctx.height == height)
		{
			return; // 内部 == 出力: 成果はそのまま(Modifies 宣言だが差し替え無し)
		}
		RenderGraph& graph{ ctx.graph };
		const RGTextureHandle sceneColorIn{ ctx.Read<SceneColorProduct>() };
		const RGTextureHandle sceneDepthIn{ ctx.Read<SceneDepthProduct>() };
		if (!ctx.Has<UpscaledColorProduct>())
		{
			ctx.Write<SceneColorProduct>(_resamplePass->AddColorPass(
				graph, sceneColorIn, graph.GetTextureDesc(sceneColorIn).format, width, height));
		}
		ctx.Write<SceneDepthProduct>(_resamplePass->AddDepthPass(graph, sceneDepthIn, width, height));
	}
}
