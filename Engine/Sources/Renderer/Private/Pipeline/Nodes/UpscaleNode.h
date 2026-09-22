#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	class ResamplePass;

	/**
	* 内部 → 出力解像度(AfterPostProcess+100 = アップスケーラの後)。ここから先の SceneColor / SceneDepth は**出力解像度**。
	* 色: アップスケーラの成果(UpscaledColor)があればそのまま、無くて内部 != 出力ならバイリニアのフォールバック。
	* 深度: 出力解像度で動くオーバーレイ(グリッド/アイコン/デバッグ線/履歴検証)の深度テスト用にポイントで揃える。
	* 内部 == 出力なら何も積まない(no-op)。
	*/
	class UpscaleNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"Upscale")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit UpscaleNode(const RenderPipelineBuildContext& context);
		~UpscaleNode() override;

		void BuildGraph(RenderPipelineContext& ctx) override;

	private:
		std::unique_ptr<ResamplePass> _resamplePass;
	};
}
