#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	class BloomPass;
	class DepthOfFieldPass;
	class MotionBlurPass;
	class SeparateTranslucencyCompositePass;

	/**
	* HDR ポストプロセス(BeforePostProcess、Taa ノードの後):(SSR 色履歴 capture)→ DOF → モーションブラー →
	* (分離半透明の合成)→ Bloom。成果 = SceneColor 差し替え(トーンマップ前の最終 HDR)。TAA は独立ノード(TaaNode)=
	* 外部アップスケーラの差し替え単位。
	*/
	class PostProcessNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"PostProcess")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit PostProcessNode(const RenderPipelineBuildContext& context);
		~PostProcessNode() override;

		void BuildGraph(RenderFrame& ctx) override;

	private:
		rhi::Device& _device;
		std::unique_ptr<BloomPass> _bloomPass;               // Bloom(r.Bloom。TAA 後の HDR へ)
		std::unique_ptr<DepthOfFieldPass> _depthOfFieldPass; // DOF(r.DOF。TAA 後・Bloom 前)
		std::unique_ptr<MotionBlurPass> _motionBlurPass;     // モーションブラー(r.MotionBlur。DOF 後)
		std::unique_ptr<SeparateTranslucencyCompositePass> _separateTranslucencyComposite; // 分離半透明の合成(DOF / MB の後・Bloom 前)
	};
}
