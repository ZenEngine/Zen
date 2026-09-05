#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	class WireframePass;

	/**
	* ワイヤフレーム表示(view の ViewMode): 全パイプラインを線描画 1 パスで置き換える。
	* Collect は Wireframe/Selection/Picking リストだけ集めている。finalColor を確定して frame.completed を立てる
	* = 以降のステージは積まれない(最小コスト)。
	*/
	class WireframeNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"Wireframe")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit WireframeNode(const RenderPipelineBuildContext& context);
		~WireframeNode() override;

		void BuildGraph(RenderPipelineContext& ctx) override;

	private:
		rhi::Device& _device;
		std::unique_ptr<WireframePass> _wireframePass;
	};
}
