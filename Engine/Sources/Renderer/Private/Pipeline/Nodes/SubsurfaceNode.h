#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	class SubsurfaceScatteringPass;

	/**
	* 肌のスクリーンスペース SSS(AfterLighting): ライティングが分離した拡散(frame.sssDiffuse)をぼかして
	* SceneColor へ合成する。desc.enableSsr=false のパイプラインには生成されない(従来の構成条件を踏襲)。
	*/
	class SubsurfaceNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"Subsurface")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit SubsurfaceNode(const RenderPipelineBuildContext& context);
		~SubsurfaceNode() override;

		void BuildGraph(RenderPipelineContext& ctx) override;
		[[nodiscard]] SubsurfaceScatteringPass& Pass() noexcept { return *_subsurfacePass; }

	private:
		rhi::Device& _device;
		std::unique_ptr<SubsurfaceScatteringPass> _subsurfacePass;
	};
}
