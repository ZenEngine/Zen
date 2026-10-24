#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	class TonemapPass;

	/**
	* 色の仕上げ(BeforeOutput+10 / Main): トーンマップ(ACES 2.0 + sRGB OETF)。OutputColor(出力解像度 HDR)→ FinalColor(LDR)を確定する。
	* 露出は ExposureProduct(Exposure ノード)を読む。FXAA は独立ノード(Fxaa)。
	* **公開の差し替え点**: Recipe で差し替えるノードは `Requires<OutputColor, Exposure>` → `Produces<FinalColor>`(LDR・sRGB・α未使用)で書く。
	*/
	class TonemapNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"Tonemap")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit TonemapNode(const RenderPipelineBuildContext& context);
		~TonemapNode() override;

		void BuildGraph(RenderFrame& ctx) override;

	private:
		std::unique_ptr<TonemapPass> _tonemapPass; // トーンマップ(ACES 2.0 + sRGB OETF)
	};
}
