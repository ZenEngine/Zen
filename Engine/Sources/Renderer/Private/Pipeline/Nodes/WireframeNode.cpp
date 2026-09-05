#include "WireframeNode.h"
#include "../PipelineCommon.h"
#include "../InternalProducts.h"
#include "GBufferNode.h"
#include <ZnCore/AssertionMacros.h>

#include "../../Debug/WireframePass.h"

#include <ZnRenderer/Pipeline/RenderPipelineContext.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderer/ReflectionProbeFeature.h>
#include <ZnRenderer/RayTracingScene.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>

namespace zen
{
	void WireframeNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		builder.Phase(RenderPhase::BeforeRendering, 10).Branches(RenderBranchMask::Wireframe)
			.Requires<DrawListsProduct>().Produces<FinalColorProduct>().RequiresCapability<IOutputServices>();
	}

	WireframeNode::WireframeNode(const RenderPipelineBuildContext& context)
		: _device{ context.device }
	{
		_wireframePass = std::make_unique<WireframePass>(context.device, context.shaders, context.psoCache);
	}

	WireframeNode::~WireframeNode()
	{

	}

	void WireframeNode::BuildGraph(RenderPipelineContext& ctx)
	{
		const DrawListsProduct::Type& drawLists{ ctx.Read<DrawListsProduct>() };

		// ピッキングは能力(Picking ノードが無い = ゲーム view では null)。
		IPickingServices* const picking{ ctx.pipeline.Capability<IPickingServices>() };

		RenderGraph& graph{ ctx.graph };
		RenderView& view{ ctx.view };
		const WireframeOutput wireframe{ _wireframePass->AddPass(graph, drawLists.wireframe, view) };
		// クリック選択(GPU ピッキング): ワイヤ表示向けのピックパス(線そのものに当てる)を能力へ委ねる。
		if (picking != nullptr)
		{
			picking->AddWireframePickPasses(ctx, drawLists.picking);
		}
		// 出力段の能力(compile が provider の存在を保証する。Output を差し替えたノードも同じ能力を提供する契約)。
		IOutputServices* const output{ ctx.pipeline.Capability<IOutputServices>() };
		ZEN_CHECK(output != nullptr);
		ctx.Write<FinalColorProduct>(output->AddReplacementOverlayPasses(ctx, wireframe.color, drawLists.selection));
	}

}
