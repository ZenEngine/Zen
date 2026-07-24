#include <ZnUiCore/Animation/UiAnimatedValue.h>
#include <ZnCore/Math/Vector2.h>
#include <ZnUiCore/Layout/UiLayoutTypes.h>
#include <ZnUiCore/Geometry/UiGeometry.h>
#include <ZnUiCore/Signals/UiBindingScope.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnUiCore/UiRoot.h>
#include <ZnUiCore/Widgets/UiShow.h>
#include <memory>
#include <utility>

namespace zen::ui
{
	void UiShow::SetChild(std::unique_ptr<UiWidget> child)
	{
		ZEN_ASSERT(_child == nullptr);
		ZEN_ASSERT(!IsMounted());
		_child = std::move(child);
		if (_child != nullptr)
		{
			SetParent(*_child, this);
		}
	}

	void UiShow::SetShown(const bool shown)
	{
		if (_shown == shown)
		{
			return;
		}
		_shown = shown;

		const UiTransitionSpec* const fade{ FindTransition(kOpacityProperty) };
		if (shown)
		{
			// 退場フェード中の再表示: マウントは生きている。今の薄さから 1 へ繋ぐ。
			if (_pendingHide)
			{
				_pendingHide = false;
				if (GetRoot() != nullptr)
				{
					GetRoot()->CancelDeferredHide(*this);
				}
			}
			if (IsMounted() && _child != nullptr && !_child->IsMounted())
			{
				MountChild();
			}
			if (fade != nullptr && fade->duration > 0.0f && IsMounted())
			{
				// 初回登場は 0 から。再表示(退場中)は現在値から自然に繋がる。
				if (!_opacity.IsAnimating() && _opacity.TargetFloat() >= 1.0f)
				{
					_opacity.SetImmediate(0.0f);
				}
				const float one{ 1.0f };
				SetAnimatedValue(_opacity, Span<const float>{ &one, 1 }, kOpacityProperty, /*affectsLayout*/ false);
			}
			else
			{
				_opacity.SetImmediate(1.0f);
			}
			InvalidateLayout();
		}
		else
		{
			if (fade != nullptr && fade->duration > 0.0f && IsMounted() && _child != nullptr && _child->IsMounted())
			{
				// 退場フェード: マウント・レイアウトを維持したまま薄くし、完了時に遅延 unmount。
				_pendingHide = true;
				const float zero{ 0.0f };
				SetAnimatedValue(_opacity, Span<const float>{ &zero, 1 }, kOpacityProperty, /*affectsLayout*/ false);
				GetRoot()->RequestDeferredHide(*this);
			}
			else
			{
				if (_child != nullptr && _child->IsMounted())
				{
					UnmountChild();
				}
				InvalidateLayout();
			}
		}
	}

	void UiShow::CompleteDeferredHide()
	{
		if (!_pendingHide)
		{
			return;
		}
		_pendingHide = false;
		if (_child != nullptr && _child->IsMounted())
		{
			UnmountChild();
		}
		InvalidateLayout();
	}

	Vector2f UiShow::MeasureContent(const UiConstraints& constraints)
	{
		if (!IsPresent() || _child == nullptr)
		{
			return Vector2f{};
		}
		const UiMargin& margin{ _child->GetLayoutParams().margin };
		const Vector2f available{
			constraints.HasBoundedWidth() ? constraints.max.GetX() - margin.Horizontal() : kUiUnbounded,
			constraints.HasBoundedHeight() ? constraints.max.GetY() - margin.Vertical() : kUiUnbounded };
		const Vector2f childSize{ _child->Measure(UiConstraints::Loose(available)) };
		return Vector2f{ childSize.GetX() + margin.Horizontal(), childSize.GetY() + margin.Vertical() };
	}

	void UiShow::ArrangeContent(const UiRect& finalRect)
	{
		if (IsPresent() && _child != nullptr)
		{
			_child->Arrange(finalRect.Deflate(_child->GetLayoutParams().margin));
		}
	}

	void UiShow::OnMounted()
	{
		// 条件 binding より前に静的に表示指定されていた場合の取りこぼし防止。
		if (_shown && _child != nullptr && !_child->IsMounted())
		{
			MountChild();
		}
	}

	void UiShow::MountChildren(UiRoot& /*root*/, UiBindingScope& /*scope*/)
	{
		// 子のマウントは SetShown / OnMounted が _childScope で行う(既定の再帰を使うと二重マウント)。
	}

	void UiShow::UnmountChildren()
	{
		if (_pendingHide)
		{
			GetRoot()->CancelDeferredHide(*this);
			_pendingHide = false;
		}
		if (_child != nullptr && _child->IsMounted())
		{
			UnmountChild();
		}
	}

	void UiShow::MountChild()
	{
		_child->Mount(*GetRoot(), _childScope);
	}

	void UiShow::UnmountChild()
	{
		// effect(子のbinding)を先に殺してから unmount する(死んだウィジェットを触らせない)。
		_childScope.Reset();
		_child->Unmount();
	}
}
