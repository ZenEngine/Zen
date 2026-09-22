#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	class TonemapPass;
	class FxaaPass;

	/**
	* 色の仕上げ(BeforeOutput+10 / Main): トーンマップ(ACES 2.0 + sRGB OETF)→ FXAA(r.AA=2)。HDR → LDR の FinalColor を確定する。
	* 露出は ExposureProduct(Exposure ノード)を読む。Recipe で差し替えるならこのノード(FinalColor を Produces すること)。
	*/
	class TonemapNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"Tonemap")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit TonemapNode(const RenderPipelineBuildContext& context);
		~TonemapNode() override;

		void BuildGraph(RenderPipelineContext& ctx) override;

	private:
		std::unique_ptr<TonemapPass> _tonemapPass; // トーンマップ(ACES 2.0 + sRGB OETF)
		std::unique_ptr<FxaaPass> _fxaaPass;       // FXAA(r.AA=2。トーンマップ後の LDR へ)
	};
}
