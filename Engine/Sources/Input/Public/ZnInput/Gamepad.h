#pragma once

#include <ZnInput/InputApi.h>
#include <ZnInput/InputTypes.h>

#include <cstddef>
#include <cstdint>
#include <memory>

namespace zen::input
{
	inline constexpr size_t MaxGamepadButtonCount = static_cast<size_t>(GamepadButton::Count);
	inline constexpr size_t MaxGamepadAxisCount = static_cast<size_t>(GamepadAxis::Count);

	struct GamepadState final
	{
		bool connected{ false };
		bool buttons[MaxGamepadButtonCount]{};
		float axes[MaxGamepadAxisCount]{};
	};

	class ZNINPUT_API IGamepadDevice
	{
	public:
		virtual ~IGamepadDevice() = default;
		virtual bool Poll(uint8_t deviceIndex, GamepadState& outState) = 0;
	};

	[[nodiscard]] ZNINPUT_API std::unique_ptr<IGamepadDevice> CreateDefaultGamepadDevice();
}
