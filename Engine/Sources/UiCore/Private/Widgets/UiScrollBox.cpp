#include <ZnUiCore/Widgets/UiWidget.h>
#include <ZnUiCore/Animation/UiEasing.h>
#include <ZnCore/Math/Vector2.h>
#include <ZnUiCore/Layout/UiLayoutTypes.h>
#include <ZnUiCore/Input/UiEvents.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnUiCore/Paint/UiPaintContext.h>
#include <ZnUiCore/Widgets/UiScrollBox.h>
#include <memory>
#include <utility>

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
	}

	void UiScrollBox::SetChild(std::unique_ptr<UiWidget> child)
	{
		ZEN_ASSERT(_child == nullptr);
		ZEN_ASSERT(!IsMounted());
		_child = std::move(child);
		if (_child != nullptr)
		{
			SetParent(*_child, this);
		}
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

	Vector2f UiScrollBox::MeasureContent(const UiConstraints& constraints)
	{
		if (_child == nullptr)
		{
			return Vector2f{};
		}
		// 縦スクロール: 主軸(縦)は無制限で子を計測し、自分の望みは子と同じ
		// (実サイズは親が決める。PreferredSize / アンカーで固定するのが通常)。
		const Vector2f available{
			constraints.HasBoundedWidth() ? constraints.max.GetX() : kUiUnbounded,
			kUiUnbounded };
		return _child->Measure(UiConstraints::Loose(available));
	}

	void UiScrollBox::ArrangeContent(const UiRect& finalRect)
	{
		if (_child == nullptr)
		{
			return;
		}
		const Vector2f childDesired{ _child->GetDesiredSize() };
		_contentLength = childDesired.GetY();
		// オフセットは max 変動(リサイズ/内容変化)に備えて毎回クランプ位置で配置する。
		const float max{ GetMaxScrollOffset() };
		const float offset{ _scrollOffset.AsFloat() < max ? _scrollOffset.AsFloat() : max };
		_child->Arrange(UiRect{
			Vector2f{ finalRect.Left(), finalRect.Top() - (offset > 0.0f ? offset : 0.0f) },
			Vector2f{ finalRect.Width(), _contentLength } });
	}

	void UiScrollBox::PaintPostChildren(UiPaintContext& context)
	{
		const float max{ GetMaxScrollOffset() };
		if (max <= 0.0f)
		{
			return;	// 全部見えている
		}
		const UiRect& rect{ GetArrangedRect() };
		const float viewHeight{ rect.Height() };
		const float thumbHeight{ viewHeight * (viewHeight / _contentLength) };
		const float thumbTravel{ viewHeight - thumbHeight };
		const float thumbTop{ rect.Top() + thumbTravel * (_scrollOffset.AsFloat() / max) };

		constexpr float kBarWidth{ 4.0f };
		const UiRect track{ rect.Right() - kBarWidth - 2.0f, rect.Top(), kBarWidth, viewHeight };
		const UiRect thumb{ track.Left(), thumbTop, kBarWidth, thumbHeight };
		context.DrawList().AddRoundedRect(track, kBarWidth * 0.5f, context.ApplyOpacity(UiColor{ 1.0f, 1.0f, 1.0f, 0.08f }.ToRgba8()));
		context.DrawList().AddRoundedRect(thumb, kBarWidth * 0.5f, context.ApplyOpacity(UiColor{ 1.0f, 1.0f, 1.0f, 0.35f }.ToRgba8()));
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
