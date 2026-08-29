#include <ZnCore/AssertionMacros.h>
#include <ZnUiCore/Paint/UiPaintContext.h>
#include <ZnUiCore/Widgets/UiScrollBox.h>

namespace zen::ui
{
	UiScrollBox::UiScrollBox()
	{
		// スクロール面はヒット対象(空き領域のホイール/クリックを受ける)+wheel 関心。
		SetVisibility(UiVisibility::Visible);
		SetWantsWheelInput(true);
		SetSemanticRole(UiSemanticRole::ScrollArea);
		SetTransition(kScrollOffsetProperty, 0.12f, UiEasing::QuadOut);	// スムーススクロール既定
		_scrollOffset.SetImmediate(0.0f);

		std::unique_ptr<UiScrollBar> bar{ std::make_unique<UiScrollBar>() };
		bar->SetOrientation(UiStackDirection::Vertical);
		bar->SetOnScroll(TDelegate<void(float)>::CreateLambda([this](const float value) { ScrollToImmediate(value); }));
		_scrollBar = bar.get();
		SetParent(*bar, this);
		_children.Add(std::move(bar));
	}

	void UiScrollBox::SetChild(std::unique_ptr<UiWidget> child)
	{
		ZEN_ASSERT(Content() == nullptr);
		ZEN_ASSERT(!IsMounted());
		if (child != nullptr)
		{
			SetParent(*child, this);
			_children.Insert(0, std::move(child));
		}
	}

	void UiScrollBox::SetScrollBarStyle(const UiScrollBarStyle& style)
	{
		_scrollBar->SetStyle(style);
	}

	float UiScrollBox::GetMaxScrollOffset() const noexcept
	{
		const float max{ _contentLength - GetArrangedRect().Height() };
		return max > 0.0f ? max : 0.0f;
	}

	void UiScrollBox::ScrollTo(const float offset)
	{
		const float max{ GetMaxScrollOffset() };
		const float clamped{ offset < 0.0f ? 0.0f : (offset > max ? max : offset) };
		SetAnimatedValue(_scrollOffset, Span<const float>{ &clamped, 1 }, kScrollOffsetProperty, /*affectsLayout*/ true);
	}

	void UiScrollBox::ScrollToImmediate(const float offset)
	{
		const float max{ GetMaxScrollOffset() };
		const float clamped{ offset < 0.0f ? 0.0f : (offset > max ? max : offset) };
		_scrollOffset.SetImmediate(clamped);
		InvalidateLayout();
	}

	Vector2f UiScrollBox::MeasureContent(const UiConstraints& constraints)
	{
		UiWidget* const content{ Content() };
		(void)_scrollBar->Measure(UiConstraints::Loose(Vector2f{ kUiUnbounded, kUiUnbounded }));
		if (content == nullptr)
		{
			return Vector2f{};
		}
		// 縦スクロール: 主軸(縦)は無制限で子を計測し、自分の望みは子と同じ
		// (実サイズは親が決める。PreferredSize / アンカーで固定するのが通常)。
		const Vector2f available{
			constraints.HasBoundedWidth() ? constraints.max.GetX() : kUiUnbounded,
			kUiUnbounded };
		return content->Measure(UiConstraints::Loose(available));
	}

	void UiScrollBox::ArrangeContent(const UiRect& finalRect)
	{
		UiWidget* const content{ Content() };
		if (content == nullptr)
		{
			_contentLength = 0.0f;
		}
		else
		{
			_contentLength = content->GetDesiredSize().GetY();
		}
		// オフセットは max 変動(リサイズ/内容変化)に備えて毎回クランプ位置で配置する。
		const float max{ GetMaxScrollOffset() };
		const float offset{ _scrollOffset.AsFloat() < max ? _scrollOffset.AsFloat() : max };
		if (content != nullptr)
		{
			content->Arrange(UiRect{
				Vector2f{ finalRect.Left(), finalRect.Top() - (offset > 0.0f ? offset : 0.0f) },
				Vector2f{ finalRect.Width(), _contentLength } });
		}
		// バー: 右端に重ねる(収まれば自動 Collapsed)。
		_scrollBar->SetRange(_contentLength, finalRect.Height());
		_scrollBar->SetValue(offset);
		const float thickness{ _scrollBar->GetDesiredSize().GetX() };
		_scrollBar->Arrange(UiRect{ finalRect.Right() - thickness - 2.0f, finalRect.Top(), thickness, finalRect.Height() });
	}

	bool UiScrollBox::OnPointerEvent(const UiPointerEvent& event)
	{
		if (event.type != UiPointerEventType::Wheel)
		{
			return false;
		}
		// ホイール上(正)=上へスクロール(オフセット減)。端でも消費する(下のカメラ等へ流さない)。
		ScrollTo(GetTargetScrollOffset() - event.wheelDelta.GetY() * _wheelStep);
		return true;
	}
}
