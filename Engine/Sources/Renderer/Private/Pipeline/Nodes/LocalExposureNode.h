#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <memory>

namespace zen
{
	class LocalExposurePass;

	/**
	* ローカル露出のグリッド生成(AfterPostProcess+75 = Exposure(+50)の後・Upscale(+100)の前。Main 分岐)。
	* 測光と同じ色(内部解像度・Bloom 合成後・局所補正前の SceneColor)から、ピボット相対の log 輝度のグリッドを作って
	* LocalExposureProduct に載せる。適用は Tonemap(出力解像度)。SceneColor は書き換えない = 測光・SSR 色履歴・
	* 反射プローブは局所補正の影響を受けない。
	* 積む条件: view の PostProcessing 表示 AND LocalExposureParams::IsActive()(強度 > 0 かつ中立でない)。
	* 診断球(r.GI.ShowProbes)を描いているあいだは積まない(照明の診断の明るさを変えない)。
	*/
	class LocalExposureNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"LocalExposure")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit LocalExposureNode(const RenderPipelineBuildContext& context);
		~LocalExposureNode() override;

		void BuildGraph(RenderFrame& ctx) override;

	private:
		std::unique_ptr<LocalExposurePass> _pass;
	};
}
