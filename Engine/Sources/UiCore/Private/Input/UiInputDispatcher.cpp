#include <ZnCore/Math/Vector2.h>
#include <ZnUiCore/Input/UiEvents.h>
#include <ZnUiCore/Input/UiHitTest.h>
#include <ZnUiCore/Input/UiInputDispatcher.h>
#include <ZnUiCore/UiRoot.h>
#include <ZnUiCore/Widgets/UiWidget.h>
#include <cstdint>
#include <cstddef>

namespace zen::ui
{
	UiWidget* UiInputDispatcher::HitTestContent(const Vector2f position) const
	{
		// 手前のレイヤーから探す(ゲームUIがシーン viewport スロットより先に当たる)。
		for (uint32_t layer{ UiRoot::kLayerCount }; layer-- > 0;)
		{
			if (UiWidget* const content{ _root->GetLayer(layer) })
			{
				if (UiWidget* const hit{ UiHitTest::Query(*content, position) })
				{
					return hit;
				}
			}
		}
		return nullptr;
	}

	bool UiInputDispatcher::QueuePointerEvent(const UiPointerEvent& event)
	{
		_queue.Add(QueuedEvent{ .pointer = event, .isNav = false });

		// 消費判定は同期に返す必要がある(InputRouter のマウスキャプチャが押下消費者を記録するため)。
		// 直近 Arrange 済みツリーへのヒットテストのみ行い、配送は Dispatch まで遅延する。
		switch (event.type)
		{
		case UiPointerEventType::Down:
			// 無効ウィジェットのヒットも「塞ぐ」=消費する(下のカメラ等へ通さない)。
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
		case UiPointerEventType::Wheel:
			// ヒットパス上に wheel を欲しがるウィジェット(ScrollBox 等)がいるときだけ消費する。
			for (UiWidget* widget{ HitTestContent(event.position) }; widget != nullptr; widget = widget->GetParent())
			{
				if (widget->WantsWheelInput() && widget->IsEnabledInHierarchy())
				{
					return true;
				}
			}
			return false;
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
				// ナビは最前面レイヤー内で回す(メニュー表示中に背後のUIへ抜けない)。
				_focus.Navigate(event.nav, _root->GetTopmostLayer());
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

	void UiInputDispatcher::SetPointerCapture(UiWidget& widget) noexcept
	{
		_pointerCapture = &widget;
	}

	void UiInputDispatcher::ReleasePointerCapture(UiWidget& widget) noexcept
	{
		if (_pointerCapture == &widget)
		{
			_pointerCapture = nullptr;
		}
	}

	void UiInputDispatcher::DispatchPointer(const UiPointerEvent& event)
	{
		switch (event.type)
		{
		case UiPointerEventType::Move:
		{
			UiWidget* const hit{ HitTestContent(event.position) };
			// hover はキャプチャ中でも実ヒットに追従(ボタン外へドラッグで hover が外れる)。
			// 無効ウィジェットは hover 対象にしない(塞ぐだけ)。
			UpdateHover(hit != nullptr && hit->IsEnabledInHierarchy() ? hit : nullptr);
			if (_pointerCapture != nullptr)
			{
				// キャプチャ中は独占配送(バブリングしない)。
				(void)_pointerCapture->DeliverPointerEvent(event);
			}
			else if (_hovered != nullptr)
			{
				(void)_hovered->DeliverPointerEvent(event);
			}
			break;
		}
		case UiPointerEventType::Down:
		{
			UiWidget* const hit{ HitTestContent(event.position) };
			if (hit == nullptr || !hit->IsEnabledInHierarchy())
			{
				break;	// 無効はここで塞ぐ(消費判定は同期段で済み)
			}
			// バブリング: leaf→root。最初に反応したウィジェットが押下追跡(キャプチャ)対象。
			UiWidget* consumer{ nullptr };
			for (UiWidget* widget{ hit }; widget != nullptr; widget = widget->GetParent())
			{
				if (widget->DeliverPointerEvent(event))
				{
					consumer = widget;
					break;
				}
			}
			UiWidget* const target{ consumer != nullptr ? consumer : hit };
			// フォーカス: 追跡対象から上へ最初の focusable。
			for (UiWidget* widget{ target }; widget != nullptr; widget = widget->GetParent())
			{
				if (widget->IsFocusable() && widget->IsEnabledInHierarchy())
				{
					_focus.SetFocus(widget);
					break;
				}
			}
			_pointerCapture = target;	// Up まで独占配送
			break;
		}
		case UiPointerEventType::Up:
		{
			UiWidget* const target{ _pointerCapture != nullptr ? _pointerCapture : HitTestContent(event.position) };
			_pointerCapture = nullptr;
			if (target != nullptr)
			{
				(void)target->DeliverPointerEvent(event);
			}
			break;
		}
		case UiPointerEventType::Wheel:
		{
			// バブリング: leaf→root。消費したところで停止(ScrollBox のネストは内側優先)。
			for (UiWidget* widget{ HitTestContent(event.position) }; widget != nullptr; widget = widget->GetParent())
			{
				if (widget->IsEnabledInHierarchy() && widget->DeliverPointerEvent(event))
				{
					break;
				}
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
