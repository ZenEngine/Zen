#include "TranslucentNode.h"
#include "../PipelineCommon.h"
#include "../InternalProducts.h"

#include "../../Translucency/TranslucentPass.h"

#include <ZnRenderer/Pipeline/RenderPipelineContext.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>

namespace zen
{
	void TranslucentNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		builder.Phase(RenderPhase::BeforeTransparents, 20)
			.Requires<DrawListsProduct>().Requires<SceneColorProduct>().Requires<SceneDepthProduct>().Optional<PathTracerStateProduct>()
			.Modifies<SceneColorProduct>();
	}

	TranslucentNode::TranslucentNode(const RenderPipelineBuildContext& context)
		: _device{ context.device }
	{
		_translucentPass = std::make_unique<TranslucentPass>();
	}

	TranslucentNode::~TranslucentNode()
	{

	}

	void TranslucentNode::BuildGraph(RenderPipelineContext& ctx)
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
		ctx.Write<SceneColorProduct>(_translucentPass->AddPass(ctx.graph, sceneColorIn, sceneDepthIn, ctx.view, drawLists.translucent));
	}

}
