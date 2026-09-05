#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	class ProbeBakePass;

	/**
	* レイトレーシング維持(BeforeLighting+40): BLAS/TLAS 更新と適応プローブボリューム GI のベイク(gi.bakevolume /
	* gi.clearprobe)。ベイク結果はライティング/プローブキャプチャ/デバッグ球が ProbeBake() 経由で読む。
	*/
	class RayTracingNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"RayTracing")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit RayTracingNode(const RenderPipelineBuildContext& context);
		~RayTracingNode() override;

		void BuildGraph(RenderPipelineContext& ctx) override;
		[[nodiscard]] ProbeBakePass& ProbeBake() noexcept { return *_probeBakePass; }

	private:
		rhi::Device& _device;
		std::unique_ptr<ProbeBakePass> _probeBakePass; // DXR プローブボリュームベイク(gi.bakevolume)
	};
}
