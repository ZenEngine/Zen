#include "UiInputBackend.h"
#include <ZnAppCore/PlatformBase/WindowEventListener.h>
#include <ZnAppCore/PlatformBase/InputReply.h>
#include <ZnUiCore/Input/UiEvents.h>
#include <ZnAppCore/PlatformBase/InputTypes.h>

#include <ZnUi/UiSystem.h>
#include <ZnUiCore/Input/UiInputDispatcher.h>
#include <cstdint>

namespace zen
{
	void UiInputBackend::OnWindowResized(PlatformBaseWindow& /*window*/, uint32_t /*newWidth*/, uint32_t /*newHeight*/)
	{
	}

	InputReply UiInputBackend::OnMouseMove(PlatformBaseWindow& /*window*/, const float x, const float y)
	{
		// OSからは物理px。UIツリーは論理px(DPIスケール除算)で扱う。
		const float inverseScale{ 1.0f / _uiSystem->GetContentScale() };
		_lastMousePosition = Vector2f{ x, y } * inverseScale;
		ui::UiInputDispatcher& dispatcher{ _uiSystem->GetRoot().GetInputDispatcher() };
		const bool consumed{ dispatcher.QueuePointerEvent(ui::UiPointerEvent{
			.type = ui::UiPointerEventType::Move, .position = _lastMousePosition }) };
		return consumed ? InputReply::Handled() : InputReply::Unhandled();
	}

	InputReply UiInputBackend::OnMouseButton(PlatformBaseWindow& /*window*/, const MouseButton button, const bool pressed,
		const KeyModifier /*modifiers*/)
	{
		ui::UiInputDispatcher& dispatcher{ _uiSystem->GetRoot().GetInputDispatcher() };
		const bool consumed{ dispatcher.QueuePointerEvent(ui::UiPointerEvent{
			.type = pressed ? ui::UiPointerEventType::Down : ui::UiPointerEventType::Up,
			.position = _lastMousePosition,
			.button = button }) };
		return consumed ? InputReply::Handled() : InputReply::Unhandled();
	}

	InputReply UiInputBackend::OnMouseWheel(PlatformBaseWindow& /*window*/, const float deltaX, const float deltaY)
	{
		ui::UiInputDispatcher& dispatcher{ _uiSystem->GetRoot().GetInputDispatcher() };
		const bool consumed{ dispatcher.QueuePointerEvent(ui::UiPointerEvent{
			.type = ui::UiPointerEventType::Wheel,
			.position = _lastMousePosition,
			.wheelDelta = Vector2f{ deltaX, deltaY } }) };
		return consumed ? InputReply::Handled() : InputReply::Unhandled();
	}

	InputReply UiInputBackend::OnKey(PlatformBaseWindow& /*window*/, const Key key, const bool pressed)
	{
		if (!pressed)
		{
			return InputReply::Unhandled();
		}
		ui::UiInputDispatcher& dispatcher{ _uiSystem->GetRoot().GetInputDispatcher() };
		// フォーカスが無ければナビキーを奪わない(HUD 表示中の矢印キーはゲームのもの)。
		if (dispatcher.GetFocusManager().GetFocused() == nullptr)
		{
			return InputReply::Unhandled();
		}

		switch (key)
		{
		case Key::UpArrow:
			dispatcher.QueueNavAction(ui::UiNavAction::Up);
			return InputReply::Handled();
		case Key::DownArrow:
			dispatcher.QueueNavAction(ui::UiNavAction::Down);
			return InputReply::Handled();
		case Key::LeftArrow:
			dispatcher.QueueNavAction(ui::UiNavAction::Left);
			return InputReply::Handled();
		case Key::RightArrow:
			dispatcher.QueueNavAction(ui::UiNavAction::Right);
			return InputReply::Handled();
		case Key::Enter:
		case Key::Space:
			dispatcher.QueueNavAction(ui::UiNavAction::Accept);
			return InputReply::Handled();
		default:
			return InputReply::Unhandled();
		}
	}
}
