#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	class ResamplePass;

	/**
	* 内部 → 出力解像度(AfterPostProcess+100 = アップスケーラの後)。成果 **OutputColor{ color, depth }** = 出力解像度。
	* SceneColor / SceneDepth(内部解像度)は差し替えない。
	* 色: アップスケーラの成果(UpscaledColor)があればそのハンドル、無くて内部 != 出力ならバイリニアのフォールバック。
	* 深度: 出力解像度で動くオーバーレイ(グリッド/アイコン/デバッグ線/履歴検証)の深度テスト用にポイントで揃える。
	* 内部 == 出力ならハンドルをそのまま渡す(コピー無し)が、成果は必ず生成する。**公開の差し替え点**(FSR 等はここを Replace するか、
	* XeSS のように UpscaledColor を Produces するノードを InsertBefore("Upscale") する)。
	*/
	class UpscaleNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"Upscale")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit UpscaleNode(const RenderPipelineBuildContext& context);
		~UpscaleNode() override;

		void BuildGraph(RenderFrame& ctx) override;

	private:
		std::unique_ptr<ResamplePass> _resamplePass;
	};
}
