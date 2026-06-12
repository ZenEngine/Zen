#pragma once
#include <cstdint>

namespace zen
{
	class PlatformBaseWindow;

	/**
	* ウィンドウイベントの通知先。
	* std::functionによるアロケーションを避けるため、生ポインタで登録する(所有しない)。
	* リスナーはウィンドウより先に登録解除すること(SetEventListener(nullptr))。
	*/
	class IWindowEventListener
	{
	public:
		virtual ~IWindowEventListener() = default;

		/** クライアント領域のサイズが変わったときに呼ばれる(最小化では呼ばれない)。 */
		virtual void OnWindowResized(PlatformBaseWindow& window, uint32_t newWidth, uint32_t newHeight) = 0;
	};
}
