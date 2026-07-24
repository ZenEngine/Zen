#include <ZnCore/Math/Vector2.h>
#include <ZnUiCore/Input/UiEvents.h>
#include <ZnAppCore/PlatformBase/InputTypes.h>
#include <ZnUiCore/Input/UiGestures.h>
#include <ZnUiCore/Widgets/UiWidget.h>

#include <cmath>

namespace zen::ui
{
	namespace
	{
		[[nodiscard]] float DistanceSquared(const Vector2f a, const Vector2f b) noexcept
		{
			const Vector2f d{ a - b };
			return d.GetX() * d.GetX() + d.GetY() * d.GetY();
		}
	}

	void UiGestureRecognizer::Tick(UiWidget& /*owner*/, float /*deltaSeconds*/)
	{
	}

	void UiGestureRecognizer::OnCancel()
	{
	}

	//--- UiClickGesture

	bool UiClickGesture::OnPointer(UiWidget& owner, const UiPointerEvent& event)
	{
		switch (event.type)
		{
		case UiPointerEventType::Down:
			if (event.button == MouseButton::Left)
			{
				_pressed = true;
				return true;
			}
			break;
		case UiPointerEventType::Up:
			if (event.button == MouseButton::Left && _pressed)
			{
				_pressed = false;
				// 領域内で離された時だけ成立(外へ逃げた release はキャンセル)。
				if (owner.GetArrangedRect().Contains(event.position))
				{
					TryFire();
				}
				return true;
			}
			break;
		default:
			break;
		}
		return false;
	}

	void UiClickGesture::Tick(UiWidget& /*owner*/, const float deltaSeconds)
	{
		_sinceLastFire += deltaSeconds;
	}

	void UiClickGesture::OnCancel()
	{
		_pressed = false;
	}

	void UiClickGesture::TryFire()
	{
		if (_sinceLastFire < multiClickGuardSeconds)
		{
			return;	// 連打ガード
		}
		_sinceLastFire = 0.0f;
		onClick.ExecuteIfBound();
	}

	//--- UiLongPressGesture

	bool UiLongPressGesture::OnPointer(UiWidget& /*owner*/, const UiPointerEvent& event)
	{
		switch (event.type)
		{
		case UiPointerEventType::Down:
			if (event.button == MouseButton::Left)
			{
				_tracking = true;
				_fired = false;
				_heldSeconds = 0.0f;
				_pressPosition = event.position;
				return true;
			}
			break;
		case UiPointerEventType::Up:
			if (_tracking)
			{
				_tracking = false;
				return true;
			}
			break;
		case UiPointerEventType::Move:
			// 動きすぎたらキャンセル(ドラッグと区別)。
			if (_tracking && DistanceSquared(event.position, _pressPosition) > moveTolerance * moveTolerance)
			{
				_tracking = false;
			}
			break;
		default:
			break;
		}
		return false;
	}

	void UiLongPressGesture::Tick(UiWidget& /*owner*/, const float deltaSeconds)
	{
		if (!_tracking || _fired)
		{
			return;
		}
		_heldSeconds += deltaSeconds;
		if (_heldSeconds >= thresholdSeconds)
		{
			_fired = true;
			onLongPress.ExecuteIfBound();
		}
	}

	void UiLongPressGesture::OnCancel()
	{
		_tracking = false;
	}

	//--- UiRepeatGesture

	bool UiRepeatGesture::OnPointer(UiWidget& /*owner*/, const UiPointerEvent& event)
	{
		switch (event.type)
		{
		case UiPointerEventType::Down:
			if (event.button == MouseButton::Left)
			{
				_tracking = true;
				_heldSeconds = 0.0f;
				_nextFireAt = initialDelaySeconds;
				onRepeat.ExecuteIfBound();	// 押下で即1回
				return true;
			}
			break;
		case UiPointerEventType::Up:
			if (_tracking)
			{
				_tracking = false;
				return true;
			}
			break;
		default:
			break;
		}
		return false;
	}

	void UiRepeatGesture::Tick(UiWidget& /*owner*/, const float deltaSeconds)
	{
		if (!_tracking)
		{
			return;
		}
		_heldSeconds += deltaSeconds;
		while (_heldSeconds >= _nextFireAt)
		{
			_nextFireAt += intervalSeconds;
			onRepeat.ExecuteIfBound();
		}
	}

	void UiRepeatGesture::OnCancel()
	{
		_tracking = false;
	}

	//--- UiDragGesture

	bool UiDragGesture::OnPointer(UiWidget& /*owner*/, const UiPointerEvent& event)
	{
		switch (event.type)
		{
		case UiPointerEventType::Down:
			if (event.button == MouseButton::Left)
			{
				_tracking = true;
				_dragging = false;
				_pressPosition = event.position;
				return true;
			}
			break;
		case UiPointerEventType::Move:
			if (_tracking && !_dragging
				&& DistanceSquared(event.position, _pressPosition) > startThreshold * startThreshold)
			{
				_dragging = true;
				onDragStart.ExecuteIfBound(event.position);
				return true;
			}
			if (_dragging)
			{
				onDragMove.ExecuteIfBound(event.position);
				return true;
			}
			break;
		case UiPointerEventType::Up:
			if (_dragging)
			{
				onDragEnd.ExecuteIfBound(event.position);
			}
			if (_tracking || _dragging)
			{
				_tracking = false;
				_dragging = false;
				return true;
			}
			break;
		default:
			break;
		}
		return false;
	}

	void UiDragGesture::OnCancel()
	{
		_tracking = false;
		_dragging = false;
	}
}
