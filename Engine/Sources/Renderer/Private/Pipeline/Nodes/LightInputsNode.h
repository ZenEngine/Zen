#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{

	/**
	* ライト/IBL 入力の解決(BeforeLighting+30。パスは積まない): scene の feature から SRV/件数/ready を
	* frame へ写す。ライティング/PT/スカイ/雲/デバッグ球が共有する。Environment の UpdateReady より後。
	*/
	class LightInputsNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"LightInputs")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit LightInputsNode(const RenderPipelineBuildContext& context);
		~LightInputsNode() override;

		void BuildGraph(RenderPipelineContext& ctx) override;

	private:
		rhi::Device& _device;

	};
}
