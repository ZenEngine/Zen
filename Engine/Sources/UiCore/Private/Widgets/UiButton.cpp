#include <ZnUiCore/Widgets/UiWidget.h>
#include <ZnUiCore/Animation/UiEasing.h>
#include <ZnCore/Delegate/Delegate.h>
#include <ZnUiCore/Widgets/UiOverlay.h>
#include <ZnUiCore/Paint/UiColor.h>
#include <ZnUiCore/Style/UiStyles.h>
#include <ZnUiCore/Input/UiEvents.h>
#include <ZnAppCore/PlatformBase/InputTypes.h>
#include <ZnUiCore/Geometry/UiGeometry.h>
#include <ZnUiCore/Paint/UiDrawList.h>
#include <ZnUiCore/Input/UiGestures.h>
#include <ZnUiCore/Paint/UiPaintContext.h>
#include <ZnUiCore/Widgets/UiButton.h>

#include <memory>
#include <utility>

namespace zen::ui
{
	UiButton::UiButton()
	{
		SetVisibility(UiVisibility::Visible);	// インタラクティブ要素=ヒット対象
		SetFocusable(true);
		SetSemanticRole(UiSemanticRole::Button);
		// 状態色は既定で短い中断可能遷移(ホバー往復の途中でも現在の色から繋がる)。
		SetTransition(kBackgroundColorProperty, 0.1f, UiEasing::QuadOut);
		_backgroundColor.SetImmediate(_normalColor);

		std::unique_ptr<UiClickGesture> click{ std::make_unique<UiClickGesture>() };
		click->onClick = TDelegate<void()>::CreateLambda([this] { _onClick.ExecuteIfBound(); });
		_click = static_cast<UiClickGesture*>(&AddGesture(std::move(click)));
	}

	void UiButton::OnPropertiesChanged()
	{
		ApplyStateColor();
		ApplyStateScale();
		UiOverlay::OnPropertiesChanged();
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

	void UiButton::SetStyle(const UiButtonStyle& style)
	{
		_normalColor = style.normal;
		_hoveredColor = style.hovered;
		_pressedColor = style.pressed;
		_disabledColor = style.disabled;
		_focusBorderColor = style.focusBorder;
		_cornerRadius = style.cornerRadius;
		_shadow = style.shadow;
		ApplyStateColor();
		InvalidatePaint();
	}

	void UiButton::OnPointerEnter()
	{
		_hovered = true;
		ApplyStateColor();
		ApplyStateScale();
	}

	void UiButton::OnPointerLeave()
	{
		_hovered = false;
		ApplyStateColor();
		ApplyStateScale();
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

	bool UiButton::OnPointerEvent(const UiPointerEvent& event)
	{
		switch (event.type)
		{
		case UiPointerEventType::Down:
			if (event.button == MouseButton::Left)
			{
				_pressed = true;
				ApplyStateColor();
				ApplyStateScale();
				return true;
			}
			break;
		case UiPointerEventType::Up:
			if (event.button == MouseButton::Left)
			{
				_pressed = false;
				ApplyStateColor();
				ApplyStateScale();
				return true;
			}
			break;
		default:
			break;
		}
		return false;
	}

	void UiButton::ApplyStateColor()
	{
		const UiColor& target{ _pressed ? _pressedColor : (_hovered ? _hoveredColor : _normalColor) };
		const float value[4]{ target.r, target.g, target.b, target.a };
		SetAnimatedValue(_backgroundColor, Span<const float>{ value, 4 }, kBackgroundColorProperty, /*affectsLayout*/ false);
	}

	void UiButton::ApplyStateScale()
	{
		const float target{ _pressed ? _pressedScale : (_hovered ? _hoverScale : 1.0f) };
		SetRenderScale(Vector2f{ target, target });	// 遷移宣言があれば現在値からブレンド
	}

	void UiButton::PaintContent(UiPaintContext& context)
	{
		const UiRect& rect{ GetArrangedRect() };
		// 実効 disabled は状態アニメを迂回して固定色(祖先の無効化は通知されないため paint 時に判定)。
		const bool enabled{ IsEnabledInHierarchy() };
		const UiColor background{ enabled ? _backgroundColor.AsColor() : _disabledColor };

		// 塗り・枠線(フォーカスリング)・ドロップシャドウを1つの SDF ボックスで出す
		// (距離場から AA 込みで生成。CPU テッセレーションもオーバードローも無い)。
		UiBoxEffects effects{};
		if (_focused && enabled)
		{
			effects.borderThickness = 2.0f;
			effects.borderColor = context.ApplyOpacity(_focusBorderColor.ToRgba8());
		}
		if (_shadow.size > 0.0f && enabled)
		{
			effects.shadowSize = _shadow.size;
			effects.shadowOffset = _shadow.offset;
			effects.shadowColor = context.ApplyOpacity(_shadow.color.ToRgba8());
		}
		context.DrawList().AddRoundedBox(
			rect, UiCornerRadii{ _cornerRadius }, context.ApplyOpacity(background.ToRgba8()), effects);
	}
}
