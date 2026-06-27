#pragma once
#include <cstdint>

namespace zen
{
	/**
	* ビューポートの寸法(と概念的な出力先)。SwapChain も CameraView も features も持たない。
	* 実体のオフスクリーン color/depth は ViewportContext::Render が毎フレーム RenderGraph で確保する。
	* ウィンドウリサイズで Resize し、aspect 追従に使う。
	*/
	class Viewport final
	{
	public:
		Viewport() = default;
		Viewport(uint32_t width, uint32_t height) : _width{ width }, _height{ height } {}

		void Resize(uint32_t width, uint32_t height) { _width = width; _height = height; }
		void SetPosition(int32_t x, int32_t y) { _x = x; _y = y; }
		[[nodiscard]] uint32_t Width() const { return _width; }
		[[nodiscard]] uint32_t Height() const { return _height; }
		[[nodiscard]] int32_t X() const { return _x; }
		[[nodiscard]] int32_t Y() const { return _y; }

		/** クライアント座標(物理px)がこのビューポート矩形内か(hit-test 用)。 */
		[[nodiscard]] bool Contains(float px, float py) const
		{
			return px >= static_cast<float>(_x) && px < static_cast<float>(_x + static_cast<int32_t>(_width))
				&& py >= static_cast<float>(_y) && py < static_cast<float>(_y + static_cast<int32_t>(_height));
		}

	private:
		uint32_t _width{ 0 };
		uint32_t _height{ 0 };
		int32_t _x{ 0 };
		int32_t _y{ 0 };
	};
}
