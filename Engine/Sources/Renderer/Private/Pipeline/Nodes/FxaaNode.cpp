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
			.Modifies<FinalColorProduct>().ModifiesIfPresent<HdrOutputColorProduct>();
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
		// HDR 表示ではシーンは HdrOutputColor にある(FinalColor はまだ透明な層)= そちらへ掛ける(HdrOutput.md §5)。
		if (const RGTextureHandle* hdrColor{ ctx.TryRead<HdrOutputColorProduct>() }; hdrColor != nullptr && hdrColor->IsValid())
		{
			ctx.Write<HdrOutputColorProduct>(_fxaaPass->AddPassHdr(ctx.graph, *hdrColor, ctx.outputWidth, ctx.outputHeight,
				ctx.view.GetDisplayOutput().paperWhiteNits));
			return;
		}
		// FinalColor は出力解像度(Tonemap が OutputColor から作る)。
		ctx.Write<FinalColorProduct>(_fxaaPass->AddPass(ctx.graph, ctx.Read<FinalColorProduct>(), ctx.outputWidth, ctx.outputHeight));
	}
}
