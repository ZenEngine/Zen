#include "FxaaNode.h"
#include "../PipelineCommon.h"

#include "../../Post/FxaaPass.h"

#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>

namespace zen
{
	void FxaaNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		builder.Phase(RenderPhase::BeforeOutput, 20).Branches(RenderBranchMask::Main)
			.Modifies<FinalColorProduct>();
	}

	FxaaNode::FxaaNode(const RenderPipelineBuildContext& context)
	{
		_fxaaPass = std::make_unique<FxaaPass>(context.device, context.shaders, context.psoCache);
	}

	FxaaNode::~FxaaNode()
	{

	}

	void FxaaNode::BuildGraph(RenderFrame& ctx)
	{
		if (EffectiveAaMode(ctx.view) != AaMode::Fxaa)
		{
			return; // 無効: FinalColor はそのまま(Modifies 宣言だが差し替え無し)
		}
		// FinalColor は出力解像度(Tonemap が OutputColor から作る)。
		ctx.Write<FinalColorProduct>(_fxaaPass->AddPass(ctx.graph, ctx.Read<FinalColorProduct>(), ctx.outputWidth, ctx.outputHeight));
	}
}
