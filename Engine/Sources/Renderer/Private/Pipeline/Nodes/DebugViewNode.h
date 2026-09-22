#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	class DebugViewPass;

	/**
	* バッファ可視化(AfterPostProcess+200 / DebugView 分岐): view の ViewMode が可視化モードなら選択バッファの表示で
	* FinalColor を確定する。露出は ExposureProduct、選択/操作オーバーレイは AfterOutput の EditorHud(全分岐)。
	*/
	class DebugViewNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"DebugView")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit DebugViewNode(const RenderPipelineBuildContext& context);
		~DebugViewNode() override;

		void BuildGraph(RenderPipelineContext& ctx) override;

	private:
		rhi::Device& _device;
		std::unique_ptr<DebugViewPass> _debugViewPass; // バッファ可視化(view の ViewMode で切り替え)
	};
}
