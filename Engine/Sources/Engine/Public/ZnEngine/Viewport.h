#pragma once
#include <cstdint>

namespace zen
{
	/**
	* ビューポートの寸法。SwapChain も CameraView も features も持たない。
	* 実体のオフスクリーン color/depth は描画時に RenderGraph で確保する。
	*
	* 位置は持たない: 「どこへ合成するか」の真実は UI layout(UiViewportSlot の arrange 結果 →
	* ViewportDrawItem)にあり、ここは「どの解像度で描くか」(aspect 追従)だけを担う。
	*/
	class Viewport final
	{
	public:
		Viewport() = default;
		Viewport(uint32_t width, uint32_t height) : _width{ width }, _height{ height } {}

		void Resize(uint32_t width, uint32_t height) { _width = width; _height = height; }
		[[nodiscard]] uint32_t Width() const { return _width; }
		[[nodiscard]] uint32_t Height() const { return _height; }

	private:
		uint32_t _width{ 0 };
		uint32_t _height{ 0 };
	};
}
