#include "UpscaleNode.h"
#include "../PipelineCommon.h"

#include "../../Post/ResamplePass.h"

#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>

namespace zen
{
	void UpscaleNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		// SceneColor/SceneDepth(内部解像度)は差し替えず、出力解像度の色+深度を **OutputColor** として必ず Produces する
		// (内部 == 出力でも生成 = 後段は解像度で分岐しない。外すと producer 不在で compile が落ちる)。
		builder.Phase(RenderPhase::AfterPostProcess, 100).Branches(RenderBranchMask::Main)
			.Requires<SceneColorProduct>().Requires<SceneDepthProduct>().Optional<UpscaledColorProduct>()
			.Produces<OutputColorProduct>();
	}

	UpscaleNode::UpscaleNode(const RenderPipelineBuildContext& context)
	{
		_resamplePass = std::make_unique<ResamplePass>(context.device, context.shaders, context.psoCache);
	}

	UpscaleNode::~UpscaleNode()
	{

	}

	void UpscaleNode::BuildGraph(RenderFrame& ctx)
	{
		const uint32_t width{ ctx.outputWidth };
		const uint32_t height{ ctx.outputHeight };
		RenderGraph& graph{ ctx.graph };
		OutputColorProduct::Type output{};
		output.color = ctx.Read<SceneColorProduct>();
		output.depth = ctx.Read<SceneDepthProduct>();
		if (ctx.width != width || ctx.height != height)
		{
			// アップスケーラの成果(出力解像度の色)があればそれ、無ければバイリニア。深度は常にポイントで出力解像度へ。
			const UpscaledColorProduct::Type* const upscaled{ ctx.TryRead<UpscaledColorProduct>() };
			output.color = (upscaled != nullptr && upscaled->color.IsValid())
				? upscaled->color
				: _resamplePass->AddColorPass(graph, output.color, graph.GetTextureDesc(output.color).format, width, height);
			output.depth = _resamplePass->AddDepthPass(graph, output.depth, width, height);
		}
		// 内部 == 出力: ハンドルをそのまま渡す(コピー無し)。それでも成果は必ず生成する(契約)。
		ctx.Write<OutputColorProduct>(output);
	}
}
