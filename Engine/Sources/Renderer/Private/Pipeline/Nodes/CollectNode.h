#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	struct RenderScenePrepareContext;

	/**
	* 収集(BeforeRendering): マテリアル追記の flush、スキニング/地形の per-frame パス、VisBuffer 有効判定、
	* メッシュレットシャドウ文脈、draw list mask の確定 → feature の CollectDrawPackets → graph 寿命へコピー。
	* 成果は frame.*Packets / visBufferEnabled / wireframeMode(ワイヤ表示では Wireframe/Selection/Picking だけ集める)。
	*/
	class CollectNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"Collect")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit CollectNode(const RenderPipelineBuildContext& context);
		~CollectNode() override;

		/** scene につき 1 回: マテリアル追記 flush・スキニング・地形(view 非依存の feature 更新)。 */
		void PrepareScene(RenderScenePrepareContext& ctx) override;
		/** view ごと: 太陽方向の大気透過率(feature の forward 入力=海洋より前に要る)。 */
		void PrepareView(RenderPipelineContext& ctx) override;
		void BuildGraph(RenderPipelineContext& ctx) override;

	private:
		rhi::Device& _device;

	};
}
