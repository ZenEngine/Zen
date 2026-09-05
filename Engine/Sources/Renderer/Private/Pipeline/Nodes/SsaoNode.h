#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	class SSAOPass;

	/**
	* SSAO(XeGTAO。BeforeLighting): 深度+法線から AO term。r.SSAO.Quality 0 / 正射影ビューでは積まない
	* (frame.ssaoTerm 無効 = ライティングは AO=1)。
	*/
	class SsaoNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"Ssao")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit SsaoNode(const RenderPipelineBuildContext& context);
		~SsaoNode() override;

		void BuildGraph(RenderPipelineContext& ctx) override;
		[[nodiscard]] SSAOPass& Pass() noexcept { return *_ssaoPass; }

	private:
		rhi::Device& _device;
		std::unique_ptr<SSAOPass> _ssaoPass;
	};
}
