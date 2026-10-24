#pragma once
#include <ZnEngine/ViewportId.h>
#include <cstdint>

namespace zen
{
	/**
	* 「この viewport を backbuffer のどこへ描くか」の 1 項目。フレームごとに発行側(UI layout =
	* UiViewportSlot の paint 走査)が作り、コンポジタ(UiRenderer)と入力配送(ViewportClientList)が
	* 消費する。
	*
	* 規約:
	*  - 矩形の真実は UI layout 側にある。ViewportContext(視点記述子)には持たせず、
	*    registry は id→context の解決元に徹する
	*  - 座標は **backbuffer の物理ピクセル空間**。DPI 変換は発行側の責務(コンポジタは変換を知らない)
	*  - **リスト順 = 合成順**(先頭が下・末尾が手前)。paint 走査順がそのまま重なり順なので、
	*    手動の zOrder は持たない(hit-test は末尾から逆順に走査する)
	*/
	struct ViewportDrawItem final
	{
		ViewportId id{};
		int32_t x{ 0 };
		int32_t y{ 0 };
		uint32_t width{ 0 };
		uint32_t height{ 0 };

		/** クライアント座標(物理px)がこの矩形内か(hit-test 用)。 */
		[[nodiscard]] bool Contains(float px, float py) const noexcept
		{
			return px >= static_cast<float>(x) && px < static_cast<float>(x + static_cast<int32_t>(width))
				&& py >= static_cast<float>(y) && py < static_cast<float>(y + static_cast<int32_t>(height));
		}
	};
}
