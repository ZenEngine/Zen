#include "TonemapNode.h"
#include "../PipelineCommon.h"

#include "../../Post/TonemapPass.h"
#include "../../Post/FxaaPass.h"
#include <ZnRenderer/PostProcess/PostProcessView.h>

#include <ZnRenderer/Pipeline/RenderPipelineContext.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>

namespace zen
{
	void TonemapNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		builder.Phase(RenderPhase::BeforeOutput, 10).Branches(RenderBranchMask::Main)
			.Requires<SceneColorProduct>().Requires<ExposureProduct>()
			.Produces<FinalColorProduct>();
	}

	TonemapNode::TonemapNode(const RenderPipelineBuildContext& context)
	{
		_tonemapPass = std::make_unique<TonemapPass>(context.device, context.shaders, context.psoCache);
		_fxaaPass = std::make_unique<FxaaPass>(context.device, context.shaders, context.psoCache);
	}

	TonemapNode::~TonemapNode()
	{

	}

	void TonemapNode::BuildGraph(RenderPipelineContext& ctx)
	{
		RenderGraph& graph{ ctx.graph };
		RenderView& view{ ctx.view };
		// Upscale の後 = 出力解像度。
		const uint32_t width{ ctx.outputWidth };
		const uint32_t height{ ctx.outputHeight };
		const RGTextureHandle sceneColor{ ctx.Read<SceneColorProduct>() };
		const ExposureProduct::Type& exposure{ ctx.Read<ExposureProduct>() };

		// ---- トーンマップ(GT + sRGB OETF): HDR → LDR。α に知覚 luma(FXAA 入力)。露出は ExposureNode の成果(設定は持たない)。 ----
		RGTextureHandle ldrColor{ _tonemapPass->AddPass(graph, sceneColor, width, height, exposure.autoState, exposure.manualExposure) };

		// ---- FXAA(r.Fxaa): LDR + α luma へ掛ける。グリッド等のエディタ描画は AA 後(AfterOutput)に乗せて鮮明に保つ。 ----
		if (EffectiveAaMode(view) == AaMode::Fxaa)
		{
			ldrColor = _fxaaPass->AddPass(graph, ldrColor, width, height);
		}
		ctx.Write<FinalColorProduct>(ldrColor);
	}
}
