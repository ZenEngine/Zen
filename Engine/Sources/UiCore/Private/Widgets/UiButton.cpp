#include <ZnUiCore/Input/UiGestures.h>
#include <ZnUiCore/Paint/UiPaintContext.h>
#include <ZnUiCore/Widgets/UiButton.h>

#include <memory>

namespace zen::ui
{
	UiButton::UiButton()
	{
		SetHitTestVisible(true);
		SetFocusable(true);
		// 状態色は既定で短い中断可能遷移(ホバー往復の途中でも現在の色から繋がる)。
		SetTransition(kBackgroundColorProperty, 0.1f, UiEasing::QuadOut);
		_backgroundColor.SetImmediate(_normalColor);

		std::unique_ptr<UiClickGesture> click{ std::make_unique<UiClickGesture>() };
		click->onClick = TDelegate<void()>::CreateLambda([this] { _onClick.ExecuteIfBound(); });
		_click = static_cast<UiClickGesture*>(&AddGesture(std::move(click)));
	}

	void UiButton::SetOnClick(TDelegate<void()>&& callback)
	{
		_onClick = std::move(callback);
	}

	void UiButton::SetNormalColor(const UiColor& color)
	{
		_normalColor = color;
		ApplyStateColor();
	}

	void UiButton::SetHoveredColor(const UiColor& color)
	{
		_hoveredColor = color;
		ApplyStateColor();
	}

	void UiButton::SetPressedColor(const UiColor& color)
	{
		_pressedColor = color;
		ApplyStateColor();
	}

	void UiButton::SetCornerRadius(const float radius)
	{
		if (_cornerRadius == radius)
		{
			return;
		}
		_cornerRadius = radius;
		InvalidatePaint();
	}

	void UiButton::SetMultiClickGuard(const float seconds)
	{
		_click->multiClickGuardSeconds = seconds;
	}

	void UiButton::OnPointerEnter()
	{
		_hovered = true;
		ApplyStateColor();
	}

	void UiButton::OnPointerLeave()
	{
		_hovered = false;
		ApplyStateColor();
	}

	void UiButton::OnFocusChanged(const bool focused)
	{
		_focused = focused;
		InvalidatePaint();
	}

	void UiButton::OnNavAccept()
	{
		// ナビの決定はクリックと同一動作(連打ガードもジェスチャ側で共有)。
		_click->TryFire();
	}

	void UiButton::OnPointerEvent(const UiPointerEvent& event)
	{
		switch (event.type)
		{
		case UiPointerEventType::Down:
			if (event.button == MouseButton::Left)
			{
				_pressed = true;
				ApplyStateColor();
			}
			break;
		case UiPointerEventType::Up:
			if (event.button == MouseButton::Left)
			{
				_pressed = false;
				ApplyStateColor();
			}
			break;
		case UiPointerEventType::Move:
			break;
		}
	}

	void UiButton::ApplyStateColor()
	{
		const UiColor& target{ _pressed ? _pressedColor : (_hovered ? _hoveredColor : _normalColor) };
		const float value[4]{ target.r, target.g, target.b, target.a };
		SetAnimatedValue(_backgroundColor, Span<const float>{ value, 4 }, kBackgroundColorProperty, /*affectsLayout*/ false);
	}

	void UiButton::PaintContent(UiPaintContext& context)
	{
		const UiRect& rect{ GetArrangedRect() };
		const UiColor background{ _backgroundColor.AsColor() };
		if (background.a > 0.0f)
		{
			context.DrawList().AddRoundedRect(rect, _cornerRadius, context.ApplyOpacity(background.ToRgba8()));
		}
		if (_focused)
		{
			context.DrawList().AddBorder(rect, 2.0f, context.ApplyOpacity(_focusBorderColor.ToRgba8()));
		}
	}
}
