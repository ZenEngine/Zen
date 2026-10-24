#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	class AutoExposurePass;

	/**
	* 露出の解決(AfterPostProcess+50 = Upscale の前。Main と DebugView の両分岐で内部解像度の SceneColor を測光): view の ExposureParams が真実。
	* Manual は自動露出パスを積まず固定 EV100、Auto はグローバル r.AutoExposure が全体スイッチ(無効時はマニュアル露出
	* フォールバック)。結果は ExposureProduct(view ごとの値。ノードの可変状態には書かない)。
	* トーンマップ(Main)とバッファ可視化(DebugView)が同じ成果を読む = 適応が 1 フレームに 2 回進むことはない。
	*/
	class ExposureNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"Exposure")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit ExposureNode(const RenderPipelineBuildContext& context);
		~ExposureNode() override;

		void BuildGraph(RenderFrame& ctx) override;

	private:
		std::unique_ptr<AutoExposurePass> _autoExposurePass; // 自動露出(r.AutoExposure で切り替え)
	};
}
