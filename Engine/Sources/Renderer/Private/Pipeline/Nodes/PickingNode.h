#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPipelineCapabilities.h>
#include <ZnRenderer/Pipeline/RenderPipelineCapabilities.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	class PickingPass;

	/**
	* GPU オブジェクトピッキング(BeforeLighting+20。エディタ専用=desc.editorOverlays): 要求のあるフレームだけ
	* ID パス + 抽出 + readback。シーン深度に depth EQUAL で描くため G-Buffer の後。
	*/
	class PickingNode final : public IRenderPipelineNode, public IPickingServices
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"Picking")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit PickingNode(const RenderPipelineBuildContext& context);
		~PickingNode() override;

		void BuildGraph(RenderPipelineContext& ctx) override;
		[[nodiscard]] void* QueryCapability(StringId capability) noexcept override;
		[[nodiscard]] PickingPass& Pass() noexcept { return *_pickingPass; }

		//--- IPickingServices ---
		void RequestPick(uint32_t x, uint32_t y) override;
		[[nodiscard]] bool HasPendingPick() const noexcept override;
		[[nodiscard]] bool TryConsumePick(uint64_t currentFrameIndex, uint32_t& outPickingId) override;
		void AddWireframePickPasses(RenderPipelineContext& ctx, Span<const DrawPacket> picking) override;

	private:
		/** 出力座標の要求を内部解像度へ写して PickingPass に渡す(BuildGraph / ワイヤ経路の直前)。 */
		void ForwardPendingPick(const RenderPipelineContext& ctx);

		rhi::Device& _device;
		std::unique_ptr<PickingPass> _pickingPass;
		bool _hasPending{ false }; // RequestPick は**出力解像度**のピクセル座標(マウス)。内部解像度へは描画時に写す
		uint32_t _pendingX{ 0 };
		uint32_t _pendingY{ 0 };
	};
}
