#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{

	/**
	* 雲影マップ(BeforeShadows+10): ライティングが太陽光へ乗算する。雲パス本体は SkyNode が所有し、
	* ここは「雲があるならその影を先に焼く」だけ(SkyNode 不在なら何もしない)。
	*/
	class CloudShadowNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"CloudShadow")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit CloudShadowNode(const RenderPipelineBuildContext& context);
		~CloudShadowNode() override;

		void BuildGraph(RenderPipelineContext& ctx) override;

	private:
		rhi::Device& _device;

	};
}
