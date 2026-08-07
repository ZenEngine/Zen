#pragma once

#include <ZnAppCore/PlatformBase/InputTypes.h>
#include <ZnCore/Strings/String.h>

#include <cstdint>

namespace zen::input
{
	enum class DeviceKind : uint8_t
	{
		Keyboard,
		Mouse,
		Gamepad,
		Touch,
	};

	enum class ControlKind : uint8_t
	{
		Key,
		MouseButton,
		MouseAxis,
		GamepadButton,
		GamepadAxis,
	};

	enum class MouseAxis : uint8_t
	{
		X,
		Y,
		WheelX,
		WheelY,
	};

	enum class GamepadButton : uint8_t
	{
		FaceDown,
		FaceRight,
		FaceLeft,
		FaceUp,
		LeftShoulder,
		RightShoulder,
		Back,
		Start,
		LeftStick,
		RightStick,
		DPadUp,
		DPadDown,
		DPadLeft,
		DPadRight,
		Count
	};

	enum class GamepadAxis : uint8_t
	{
		LeftX,
		LeftY,
		RightX,
		RightY,
		LeftTrigger,
		RightTrigger,
		Count
	};

	struct ControlId final
	{
		DeviceKind device{ DeviceKind::Keyboard };
		ControlKind kind{ ControlKind::Key };
		uint16_t code{ 0 };
		uint8_t deviceIndex{ 0 };

		[[nodiscard]] static constexpr ControlId FromKey(Key key) noexcept
		{
			return ControlId{
				.device = DeviceKind::Keyboard,
				.kind = ControlKind::Key,
				.code = static_cast<uint16_t>(key)
			};
		}

		[[nodiscard]] static constexpr ControlId FromMouseButton(MouseButton button) noexcept
		{
			return ControlId{
				.device = DeviceKind::Mouse,
				.kind = ControlKind::MouseButton,
				.code = static_cast<uint16_t>(button)
			};
		}

		[[nodiscard]] static constexpr ControlId FromMouseAxis(MouseAxis axis) noexcept
		{
			return ControlId{
				.device = DeviceKind::Mouse,
				.kind = ControlKind::MouseAxis,
				.code = static_cast<uint16_t>(axis)
			};
		}

		[[nodiscard]] static constexpr ControlId FromGamepadButton(GamepadButton button, uint8_t deviceIndex = 0) noexcept
		{
			return ControlId{
				.device = DeviceKind::Gamepad,
				.kind = ControlKind::GamepadButton,
				.code = static_cast<uint16_t>(button),
				.deviceIndex = deviceIndex
			};
		}

		[[nodiscard]] static constexpr ControlId FromGamepadAxis(GamepadAxis axis, uint8_t deviceIndex = 0) noexcept
		{
			return ControlId{
				.device = DeviceKind::Gamepad,
				.kind = ControlKind::GamepadAxis,
				.code = static_cast<uint16_t>(axis),
				.deviceIndex = deviceIndex
			};
		}

		[[nodiscard]] constexpr bool operator==(const ControlId&) const noexcept = default;
	};

	enum class InputActionValueType : uint8_t
	{
		Bool,
		Axis1D,
		Axis2D,
		Axis3D,
	};

	struct InputActionValue final
	{
		float x{ 0.0f };
		float y{ 0.0f };
		float z{ 0.0f };

		[[nodiscard]] static constexpr InputActionValue Bool(bool value) noexcept
		{
			return InputActionValue{ .x = value ? 1.0f : 0.0f };
		}

		[[nodiscard]] static constexpr InputActionValue Axis1D(float value) noexcept
		{
			return InputActionValue{ .x = value };
		}

		[[nodiscard]] static constexpr InputActionValue Axis2D(float inX, float inY) noexcept
		{
			return InputActionValue{ .x = inX, .y = inY };
		}

		// 判定は IsActuated と同じ「閾値より大きい」(>= だと閾値 0 の明示バインドが常時 true になる)。
		[[nodiscard]] constexpr bool AsBool(float threshold = 0.5f) const noexcept { return x > threshold; }
		[[nodiscard]] constexpr float Axis1D() const noexcept { return x; }
	};

	enum class InputTriggerEvent : uint8_t
	{
		None,
		Started,
		Ongoing,
		Triggered,
		Completed,
		Canceled,
	};

	enum class TriggerKind : uint8_t
	{
		Down,
		Pressed,
		Released,

		/// <summary>長押し。押下で Started、規定時間(InputTriggerDesc::durationSeconds)保持で Triggered
		/// (1 回)、以後 Ongoing。時間前に離すと Canceled、発火後に離すと Completed。</summary>
		Hold,

		/// <summary>短押し。押下で Started、規定時間**以内**に離すと Triggered。
		/// 超過した時点で Canceled(以後そのプレスでは発火しない)。</summary>
		Tap,
	};

	enum class ModifierKind : uint8_t
	{
		None,
		NegateX,

		/// <summary>軸別デッドゾーン(成分ごとに独立判定)。トリガー等の 1D 向け。</summary>
		DeadZone,
		Scale,

		/// <summary>放射状デッドゾーン(ベクトル長で判定+再スケール)。スティックの 2D 入力は
		/// 軸別だと斜めの感触が壊れるので必ずこちらを使う。parameter0=下限, parameter1=上限(0 なら 1)。</summary>
		DeadZoneRadial,

		/// <summary>X と Y の入れ替え。1D コントロールを Y 成分へ流す(WASD→Axis2D 合成)ときに使う。</summary>
		SwizzleYX,
	};
}
