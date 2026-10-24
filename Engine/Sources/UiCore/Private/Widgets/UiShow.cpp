#include <ZnCore/AssertionMacros.h>
#include <ZnUiCore/UiRoot.h>
#include <ZnUiCore/Widgets/UiShow.h>

namespace zen::ui
{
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
			if (IsMounted() && GetContent() != nullptr && !GetContent()->IsMounted())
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
			if (fade != nullptr && fade->duration > 0.0f && IsMounted() && GetContent() != nullptr && GetContent()->IsMounted())
			{
				// 退場フェード: マウント・レイアウトを維持したまま薄くし、完了時に遅延 unmount。
				_pendingHide = true;
				const float zero{ 0.0f };
				SetAnimatedValue(_opacity, Span<const float>{ &zero, 1 }, kOpacityProperty, /*affectsLayout*/ false);
				GetRoot()->RequestDeferredHide(*this);
			}
			else
			{
				if (GetContent() != nullptr && GetContent()->IsMounted())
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
		if (GetContent() != nullptr && GetContent()->IsMounted())
		{
			UnmountChild();
		}
		InvalidateLayout();
	}

	Vector2f UiShow::MeasureContent(const UiConstraints& constraints)
	{
		// 計測は「margin ぶん狭い空間(0 未満にしない)+ margin」= ボタンと同じ共通処理。
		return IsPresent() ? UiAlignedContent::Measure(GetContent(), constraints) : Vector2f{};
	}

	void UiShow::ArrangeContent(const UiRect& finalRect)
	{
		// 配置は margin を除いた領域いっぱい(Show は揃えを読まない = Slot は margin だけ)。
		UiWidget* const content{ GetContent() };
		if (IsPresent() && content != nullptr)
		{
			content->Arrange(finalRect.Deflate(content->GetLayoutParams().margin));
		}
	}

	void UiShow::OnMounted()
	{
		// 条件 binding より前に静的に表示指定されていた場合の取りこぼし防止。
		if (_shown && GetContent() != nullptr && !GetContent()->IsMounted())
		{
			MountChild();
		}
	}

	void UiShow::MountChildren(UiRoot& /*root*/, UiMountScope& /*scope*/)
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
		if (GetContent() != nullptr && GetContent()->IsMounted())
		{
			UnmountChild();
		}
	}

	void UiShow::MountChild()
	{
		GetContent()->Mount(*GetRoot(), _childScope);
	}

	void UiShow::UnmountChild()
	{
		// effect(子のbinding)を先に殺してから unmount する(死んだウィジェットを触らせない)。
		_childScope.Reset();
		GetContent()->Unmount();
	}
}
