#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	class TranslucentPass;

	/**
	* 半透明 forward(BeforeTransparents+20。TranslucencyPass.md): スカイ/雲/水の後・TAA 前。PT 有効時はスキップ。
	*/
	class TranslucentNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"Translucent")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit TranslucentNode(const RenderPipelineBuildContext& context);
		~TranslucentNode() override;

		void BuildGraph(RenderPipelineContext& ctx) override;

	private:
		rhi::Device& _device;
		std::unique_ptr<TranslucentPass> _translucentPass; // 半透明 forward(Translucent リスト消費。TAA 前)
	};
}
