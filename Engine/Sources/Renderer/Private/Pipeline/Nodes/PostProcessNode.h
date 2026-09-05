#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	class TaaPass;
	class BloomPass;
	class DepthOfFieldPass;
	class MotionBlurPass;

	/**
	* HDR ポストプロセス(BeforePostProcess): TAA →(SSR 色履歴 capture)→ DOF → モーションブラー → Bloom。
	* 成果 = SceneColor 差し替え(トーンマップ前の最終 HDR)。
	*/
	class PostProcessNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"PostProcess")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit PostProcessNode(const RenderPipelineBuildContext& context);
		~PostProcessNode() override;

		void BuildGraph(RenderPipelineContext& ctx) override;

	private:
		rhi::Device& _device;
		std::unique_ptr<TaaPass> _taaPass;                   // TAA resolve(r.AA=1。履歴は ViewId 毎)
		std::unique_ptr<BloomPass> _bloomPass;               // Bloom(r.Bloom。TAA 後の HDR へ)
		std::unique_ptr<DepthOfFieldPass> _depthOfFieldPass; // DOF(r.DOF。TAA 後・Bloom 前)
		std::unique_ptr<MotionBlurPass> _motionBlurPass;     // モーションブラー(r.MotionBlur。DOF 後)
	};
}
