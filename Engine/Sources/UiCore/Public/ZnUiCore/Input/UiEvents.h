#pragma once

#include <ZnAppCore/PlatformBase/InputTypes.h>
#include <ZnCore/Math/Vector2.h>

#include <cstdint>

namespace zen::ui
{
	enum class UiPointerEventType : uint8_t
	{
		Move,
		Down,
		Up,
		Wheel,
	};

	/** ポインタイベント(座標は UiRoot ローカル・論理px)。 */
	struct UiPointerEvent final
	{
		UiPointerEventType type{ UiPointerEventType::Move };
		Vector2f position{};
		MouseButton button{ MouseButton::Left };
		Vector2f wheelDelta{};	// 1ノッチ=1.0(Wheel のみ)
	};

	/** フォーカスナビゲーション(キーボード/ゲームパッドから中立化した操作)。 */
	enum class UiNavAction : uint8_t
	{
		Up,
		Down,
		Left,
		Right,
		Accept,
		Back,
	};
}
