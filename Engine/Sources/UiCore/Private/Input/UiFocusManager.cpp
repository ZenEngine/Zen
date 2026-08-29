#include <ZnCore/Containers/TempArray.h>
#include <ZnUiCore/Input/UiFocusManager.h>
#include <ZnUiCore/Widgets/UiWidget.h>

namespace zen::ui
{
	namespace
	{
		void CollectFocusable(UiWidget& widget, const bool parentEnabled, TempArray<UiWidget*>& out)
		{
			// 描画されていないもの(Hidden/Collapsed)と実効 disabled はナビ対象外。
			if (!widget.IsPaintVisible())
			{
				return;
			}
			const bool enabled{ parentEnabled && widget.IsEnabled() };
			if (widget.IsFocusable() && enabled)
			{
				out.Add(&widget);
			}
			for (const std::unique_ptr<UiWidget>& child : widget.GetChildren())
			{
				CollectFocusable(*child, enabled, out);
			}
		}
	}

	void UiFocusManager::SetFocus(UiWidget* widget)
	{
		if (_focused == widget)
		{
			return;
		}
		UiWidget* const previous{ _focused };
		_focused = widget;
		if (previous != nullptr)
		{
			previous->OnFocusChanged(false);
		}
		if (_focused != nullptr)
		{
			_focused->OnFocusChanged(true);
		}
	}

	void UiFocusManager::Navigate(const UiNavAction action, UiWidget* contentRoot)
	{
		if (action == UiNavAction::Accept)
		{
			if (_focused != nullptr && _focused->IsEnabledInHierarchy())
			{
				_focused->OnNavAccept();
			}
			return;
		}
		if (action == UiNavAction::Back)
		{
			SetFocus(nullptr);
			return;
		}
		// 左右はまずフォーカス中ウィジェットに値調整の機会を与える(スライダー等)。
		if ((action == UiNavAction::Left || action == UiNavAction::Right)
			&& _focused != nullptr && _focused->IsEnabledInHierarchy()
			&& _focused->OnNavAdjust(action == UiNavAction::Right ? 1 : -1))
		{
			return;
		}
		if (contentRoot == nullptr)
		{
			return;
		}

		TempArray<UiWidget*> focusables;
		CollectFocusable(*contentRoot, /*parentEnabled*/ true, focusables);
		if (focusables.IsEmpty())
		{
			SetFocus(nullptr);
			return;
		}

		// 現在位置を探す(未フォーカスなら先頭へ)。
		std::size_t current{ TempArray<UiWidget*>::npos };
		for (std::size_t i{ 0 }; i < focusables.Num(); ++i)
		{
			if (focusables[i] == _focused)
			{
				current = i;
				break;
			}
		}
		if (current == TempArray<UiWidget*>::npos)
		{
			SetFocus(focusables[0]);
			return;
		}

		const bool forward{ action == UiNavAction::Down || action == UiNavAction::Right || action == UiNavAction::Next };
		const std::size_t count{ focusables.Num() };
		const std::size_t next{ forward ? (current + 1) % count : (current + count - 1) % count };
		SetFocus(focusables[next]);
	}

	void UiFocusManager::FocusFirst(UiWidget* contentRoot)
	{
		if (contentRoot == nullptr)
		{
			return;
		}
		TempArray<UiWidget*> focusables;
		CollectFocusable(*contentRoot, /*parentEnabled*/ true, focusables);
		if (!focusables.IsEmpty())
		{
			SetFocus(focusables[0]);
		}
	}

	void UiFocusManager::ClearIfFocused(UiWidget& widget) noexcept
	{
		if (_focused == &widget)
		{
			// OnFocusChanged は呼ばない(unmount/破棄経路。死にゆくウィジェットを触らない)。
			_focused = nullptr;
		}
	}
}
