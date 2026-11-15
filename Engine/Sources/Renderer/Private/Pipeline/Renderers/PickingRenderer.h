#pragma once

#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/Pipeline/RenderPipelineDesc.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	class PickingPass;

	/**
	* GPU オブジェクトピッキング(BeforeLighting+20。エディタ専用=desc.editorOverlays): 要求のあるフレームだけ
	* ID パス + 抽出 + readback。シーン深度に depth EQUAL で描くため G-Buffer の後。
	*/
	class PickingRenderer final
	{
	public:
		explicit PickingRenderer(const RenderPipelineBuildContext& context);
		~PickingRenderer();

		void AddPasses(RenderFrame& ctx);
		[[nodiscard]] PickingPass& Pass() noexcept { return *_pickingPass; }

		/** ピクセル座標(出力解像度)でピックを要求する(最後の要求が勝つ)。 */
		void RequestPick(uint32_t x, uint32_t y);
		[[nodiscard]] bool HasPendingPick() const noexcept;
		[[nodiscard]] bool TryConsumePick(uint64_t currentFrameIndex, uint32_t& outPickingId);
		void AddWireframePickPasses(RenderFrame& ctx, Span<const DrawPacket> picking);

	private:
		/** 出力座標の要求を内部解像度へ写して PickingPass に渡す(AddPasses / ワイヤ経路の直前)。 */
		void ForwardPendingPick(const RenderFrame& ctx);

		rhi::Device& _device;
		std::unique_ptr<PickingPass> _pickingPass;
		bool _hasPending{ false }; // RequestPick は**出力解像度**のピクセル座標(マウス)。内部解像度へは描画時に写す
		uint32_t _pendingX{ 0 };
		uint32_t _pendingY{ 0 };
	};
}
