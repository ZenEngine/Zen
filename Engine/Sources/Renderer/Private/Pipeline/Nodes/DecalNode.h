#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	class DecalPass;

	/**
	* G-Buffer デカール(AfterGBuffer): 法線を書き換えるため SSAO/ライティングより前。可視デカール 0 個は no-op。
	*/
	class DecalNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"Decal")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit DecalNode(const RenderPipelineBuildContext& context);
		~DecalNode() override;

		void BuildGraph(RenderPipelineContext& ctx) override;

	private:
		rhi::Device& _device;
		std::unique_ptr<DecalPass> _decalPass;
	};
}
