#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>

namespace zen
{
	/**
	* エフェクトの GPU シミュレーション(BeforeTransparents: 深度衝突に最終のシーン深度を使い、描画する半透明パスの直前に置く。
	* 描画は半透明パスが Translucent リストから行う)。device のフレーム番号で 1 フレーム 1 回。
	*/
	class EffectNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"Effect")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit EffectNode(const RenderPipelineBuildContext& context);
		~EffectNode() override;

		void BuildGraph(RenderFrame& ctx) override;

	private:
		rhi::Device& _device;
	};
}
