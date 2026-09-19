#include <ZnInput/PlayerInput.h>
#include <ZnInput/KeyboardMouseBridge.h>

namespace zen::input
{
	PlayerInput::PlayerInput(const int32_t index, const PlayerInputDesc& desc)
		: _index{ index }
		, _desc{ desc }
	{
		_mappings.Bind(_system);
	}

	void PlayerInput::Tick(const float deltaSeconds, const KeyboardMouseBridge* keyboardMouse, const Span<const GamepadState> pads)
	{
		if (_desc.keyboardMouse && keyboardMouse != nullptr)
		{
			keyboardMouse->ApplyTo(_system);
		}
		// 割り当てパッドをローカル番号 0.. に詰めて流し込む。余ったローカル番号は未接続として書く
		// (割り当てが減ったフレームに古い状態が残らない)。
		uint8_t local{ 0 };
		for (size_t physical{ 0 }; physical < pads.size() && physical < 8 && local < kMaxGamepadsPerPlayer; ++physical)
		{
			if ((_desc.gamepadMask & static_cast<uint8_t>(1u << physical)) == 0)
			{
				continue;
			}
			_system.SetGamepadState(local, pads[physical]);
			++local;
		}
		for (; local < kMaxGamepadsPerPlayer; ++local)
		{
			_system.SetGamepadState(local, GamepadState{});
		}
		_system.Tick(deltaSeconds);
	}
}
