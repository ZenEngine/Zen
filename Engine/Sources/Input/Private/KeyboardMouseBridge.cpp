#include <ZnInput/KeyboardMouseBridge.h>

#include <cstddef>

namespace zen::input
{
	void KeyboardMouseBridge::ApplyTo(InputSystem& system) const
	{
		for (const RawInputEvent& change : _changes)
		{
			system.SetControlValue(change.control, change.value); // 発生順に書く=最後の状態が残る
		}
		system.SetControlValue(ControlId::FromMouseAxis(MouseAxis::X), InputActionValue::Axis1D(_accumulatedDeltaX));
		system.SetControlValue(ControlId::FromMouseAxis(MouseAxis::Y), InputActionValue::Axis1D(_accumulatedDeltaY));
		system.SetControlValue(ControlId::FromMouseAxis(MouseAxis::WheelX), InputActionValue::Axis1D(_accumulatedWheelX));
		system.SetControlValue(ControlId::FromMouseAxis(MouseAxis::WheelY), InputActionValue::Axis1D(_accumulatedWheelY));
	}

	void KeyboardMouseBridge::EndFrame()
	{
		_changes.clear();
		_accumulatedDeltaX = 0.0f;
		_accumulatedDeltaY = 0.0f;
		_accumulatedWheelX = 0.0f;
		_accumulatedWheelY = 0.0f;
	}

	void KeyboardMouseBridge::ReleaseAll()
	{
		for (size_t index{ 0 }; index < 256; ++index)
		{
			if ((_keysDown[index / 8] & static_cast<uint8_t>(1u << (index % 8))) != 0)
			{
				_changes.push_back(RawInputEvent{ .control = ControlId::FromKey(static_cast<Key>(index)), .value = InputActionValue::Bool(false) });
			}
		}
		for (uint32_t button{ 0 }; button < static_cast<uint32_t>(MouseButton::Count); ++button)
		{
			if ((_buttonsDown & (1u << button)) != 0)
			{
				_changes.push_back(RawInputEvent{ .control = ControlId::FromMouseButton(static_cast<MouseButton>(button)), .value = InputActionValue::Bool(false) });
			}
		}
		for (uint8_t& bits : _keysDown)
		{
			bits = 0;
		}
		_buttonsDown = 0;
		_haveLastMouse = false;
		_accumulatedDeltaX = 0.0f;
		_accumulatedDeltaY = 0.0f;
		_accumulatedWheelX = 0.0f;
		_accumulatedWheelY = 0.0f;
	}

	InputReply KeyboardMouseBridge::OnKey(PlatformBaseWindow& /*window*/, const Key key, const bool pressed)
	{
		const auto index{ static_cast<size_t>(key) };
		if (index < 256)
		{
			const auto bit{ static_cast<uint8_t>(1u << (index % 8)) };
			if (pressed) { _keysDown[index / 8] |= bit; } else { _keysDown[index / 8] &= static_cast<uint8_t>(~bit); }
			_changes.push_back(RawInputEvent{ .control = ControlId::FromKey(key), .value = InputActionValue::Bool(pressed) });
		}
		return InputReply::Unhandled();
	}

	InputReply KeyboardMouseBridge::OnMouseMove(PlatformBaseWindow& /*window*/, const float x, const float y)
	{
		if (_haveLastMouse)
		{
			_accumulatedDeltaX += x - _lastMouseX;
			_accumulatedDeltaY += y - _lastMouseY;
		}
		_lastMouseX = x;
		_lastMouseY = y;
		_haveLastMouse = true;
		return InputReply::Unhandled();
	}

	InputReply KeyboardMouseBridge::OnMouseButton(PlatformBaseWindow& /*window*/, const MouseButton button,
		const bool pressed, KeyModifier /*modifiers*/)
	{
		const auto index{ static_cast<uint32_t>(button) };
		if (index < static_cast<uint32_t>(MouseButton::Count))
		{
			if (pressed) { _buttonsDown |= (1u << index); } else { _buttonsDown &= ~(1u << index); }
			_changes.push_back(RawInputEvent{ .control = ControlId::FromMouseButton(button), .value = InputActionValue::Bool(pressed) });
		}
		return InputReply::Unhandled();
	}

	InputReply KeyboardMouseBridge::OnMouseWheel(PlatformBaseWindow& /*window*/, const float deltaX, const float deltaY)
	{
		_accumulatedWheelX += deltaX;
		_accumulatedWheelY += deltaY;
		return InputReply::Unhandled();
	}

	void KeyboardMouseBridge::OnFocusChanged(PlatformBaseWindow& /*window*/, const bool focused)
	{
		if (!focused)
		{
			ReleaseAll();
		}
	}
}
