#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	class FxaaPass;

	/**
	* FXAA(BeforeOutput+20 / Main): r.AA=2 のとき FinalColor(LDR sRGB)へ掛けて差し替える。luma は RGB から自前計算するので
	* 入力契約は FinalColor の契約(LDR・sRGB・α未使用)だけ = Tonemap を Recipe で差し替えても FXAA は独立して残る。
	* エディタ描画(SceneOverlay / EditorHud)は AfterOutput = この後に乗る(AA でにじまない)。
	*/
	class FxaaNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"Fxaa")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit FxaaNode(const RenderPipelineBuildContext& context);
		~FxaaNode() override;

		void BuildGraph(RenderFrame& ctx) override;

	private:
		std::unique_ptr<FxaaPass> _fxaaPass;
	};
}
