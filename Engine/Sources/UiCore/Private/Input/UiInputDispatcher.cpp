#include <ZnUiCore/Input/UiHitTest.h>
#include <ZnUiCore/Input/UiInputDispatcher.h>
#include <ZnUiCore/UiRoot.h>
#include <ZnUiCore/Widgets/UiWidget.h>

namespace zen::ui
{
	UiWidget* UiInputDispatcher::HitTestContent(const Vector2f position) const
	{
		UiWidget* const content{ _root->GetContent() };
		return content != nullptr ? UiHitTest::Query(*content, position) : nullptr;
	}

	bool UiInputDispatcher::QueuePointerEvent(const UiPointerEvent& event)
	{
		_queue.Add(QueuedEvent{ .pointer = event, .isNav = false });

		// 消費判定は同期に返す必要がある(InputRouter のマウスキャプチャが押下消費者を記録するため)。
		// 直近 Arrange 済みツリーへのヒットテストのみ行い、配送は Dispatch まで遅延する。
		switch (event.type)
		{
		case UiPointerEventType::Down:
			_syncPressTracking = HitTestContent(event.position) != nullptr;
			return _syncPressTracking;
		case UiPointerEventType::Up:
		{
			const bool consume{ _syncPressTracking };
			_syncPressTracking = false;
			return consume;
		}
		case UiPointerEventType::Move:
			return _syncPressTracking;
		}
		return false;
	}

	void UiInputDispatcher::QueueNavAction(const UiNavAction action)
	{
		_queue.Add(QueuedEvent{ .nav = action, .isNav = true });
	}

	void UiInputDispatcher::Dispatch(const float deltaSeconds)
	{
		for (std::size_t i{ 0 }; i < _queue.Num(); ++i)
		{
			const QueuedEvent event{ _queue[i] };	// 配送中の再入(SetContent等)に備えてコピー
			if (event.isNav)
			{
				_focus.Navigate(event.nav, _root->GetContent());
			}
			else
			{
				DispatchPointer(event.pointer);
			}
		}
		_queue.Reset();

		// 時間依存ジェスチャ(長押し/リピート/連打ガード)は押下追跡中のウィジェットで前進する。
		if (_pointerCapture != nullptr)
		{
			_pointerCapture->TickGestures(deltaSeconds);
		}
		else if (_hovered != nullptr)
		{
			_hovered->TickGestures(deltaSeconds);
		}
	}

	void UiInputDispatcher::DispatchPointer(const UiPointerEvent& event)
	{
		switch (event.type)
		{
		case UiPointerEventType::Move:
		{
			UiWidget* const hit{ HitTestContent(event.position) };
			// hover はキャプチャ中でも実ヒットに追従させる(ボタン外へドラッグで hover が外れる)。
			UpdateHover(hit);
			if (UiWidget* const target{ _pointerCapture != nullptr ? _pointerCapture : hit })
			{
				target->RoutePointerEvent(event);
			}
			break;
		}
		case UiPointerEventType::Down:
		{
			UiWidget* const target{ HitTestContent(event.position) };
			if (target != nullptr)
			{
				// クリックでフォーカス移動(focusable のみ)。
				if (target->IsFocusable())
				{
					_focus.SetFocus(target);
				}
				_pointerCapture = target;	// Up まで独占配送
				target->RoutePointerEvent(event);
			}
			break;
		}
		case UiPointerEventType::Up:
		{
			UiWidget* const target{ _pointerCapture != nullptr ? _pointerCapture : HitTestContent(event.position) };
			_pointerCapture = nullptr;
			if (target != nullptr)
			{
				target->RoutePointerEvent(event);
			}
			break;
		}
		}
	}

	void UiInputDispatcher::UpdateHover(UiWidget* hovered)
	{
		if (_hovered == hovered)
		{
			return;
		}
		UiWidget* const previous{ _hovered };
		_hovered = hovered;
		if (previous != nullptr)
		{
			previous->OnPointerLeave();
		}
		if (_hovered != nullptr)
		{
			_hovered->OnPointerEnter();
		}
	}

	void UiInputDispatcher::OnWidgetUnmounted(UiWidget& widget) noexcept
	{
		if (_pointerCapture == &widget)
		{
			_pointerCapture = nullptr;
		}
		if (_hovered == &widget)
		{
			// Leave は呼ばない(unmount 経路。死にゆくウィジェットを触らない)。
			_hovered = nullptr;
		}
		_focus.ClearIfFocused(widget);
	}
}
