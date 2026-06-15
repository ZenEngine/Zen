#pragma once
#include <ZnAppCore/AppCoreApi.h>
#include <cstdint>
#include <ZnAppCore/PlatformBase/InputTypes.h>

namespace zen
{
	class PlatformBaseWindow;

	/**
	* ウィンドウ・入力イベントの通知先。
	* std::functionによるアロケーションを避けるため、生ポインタで登録する(所有しない)。
	* リスナーはウィンドウより先に登録解除すること(SetEventListener(nullptr))。
	*
	* 入力イベントはプラットフォーム非依存の型(Key/MouseButton)で発行される。
	* これによりImGui等の上位層はOS APIに直接依存せず、全プラットフォームで同じ経路を使える。
	*/
	class ZNAPPCORE_API IWindowEventListener
	{
	public:
		virtual ~IWindowEventListener() = default;

		/** クライアント領域のサイズが変わったときに呼ばれる(最小化では呼ばれない)。 */
		virtual void OnWindowResized(PlatformBaseWindow& window, uint32_t newWidth, uint32_t newHeight) = 0;

		//--- 入力(既定は空実装。必要なものだけオーバーライドすればよい)。

		/** マウスがクライアント領域内で移動した(座標は物理ピクセル、クライアント原点)。 */
		virtual void OnMouseMove(PlatformBaseWindow& /*window*/, float /*x*/, float /*y*/) {}
		/** マウスボタンの押下/解放。 */
		virtual void OnMouseButton(PlatformBaseWindow& /*window*/, MouseButton /*button*/, bool /*pressed*/) {}
		/** マウスホイール(縦・横)。1ノッチ=1.0。 */
		virtual void OnMouseWheel(PlatformBaseWindow& /*window*/, float /*deltaX*/, float /*deltaY*/) {}
		/** キーの押下/解放。 */
		virtual void OnKey(PlatformBaseWindow& /*window*/, Key /*key*/, bool /*pressed*/) {}
		/** 文字入力(UTF-32コードポイント)。テキスト入力用。 */
		virtual void OnChar(PlatformBaseWindow& /*window*/, uint32_t /*codepoint*/) {}
		/** ウィンドウのフォーカス取得/喪失。 */
		virtual void OnFocusChanged(PlatformBaseWindow& /*window*/, bool /*focused*/) {}
		/** DPIスケールが変わった(モニタ間移動など)。 */
		virtual void OnDpiChanged(PlatformBaseWindow& /*window*/, float /*dpiScale*/) {}
	};
}
