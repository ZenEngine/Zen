#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	class SsrPass;

	/**
	* Stochastic SSR(BeforeLighting+10): 前フレーム最終 HDR を色ソースに反射項を作る(ライティングが最上層として合成)。
	* desc.enableSsr=false のパイプラインには生成されない(FindNode<SsrNode>() == null)。
	*/
	class SsrNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"Ssr")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit SsrNode(const RenderPipelineBuildContext& context);
		~SsrNode() override;

		void BuildGraph(RenderPipelineContext& ctx) override;
		[[nodiscard]] SsrPass& Pass() noexcept { return *_ssrPass; }

	private:
		rhi::Device& _device;
		std::unique_ptr<SsrPass> _ssrPass;
	};
}
