#include <ZnUiCore/Widgets/UiWidget.h>
#include <ZnUiCore/Style/UiStyles.h>
#include <ZnCore/Math/Vector2.h>
#include <ZnUiCore/Layout/UiLayoutTypes.h>
#include <ZnUiCore/Geometry/UiGeometry.h>
#include <ZnUiCore/Input/UiEvents.h>
#include <ZnAppCore/PlatformBase/InputTypes.h>
#include <ZnUiCore/Paint/UiColor.h>
#include <ZnUiCore/Paint/UiPaintContext.h>
#include <ZnUiCore/Widgets/UiSlider.h>

namespace zen::ui
{
	namespace
	{
		[[nodiscard]] float Clamp01(const float value) noexcept
		{
			return value < 0.0f ? 0.0f : (value > 1.0f ? 1.0f : value);
		}
	}

	UiSlider::UiSlider()
	{
		SetVisibility(UiVisibility::Visible);
		SetFocusable(true);
		SetSemanticRole(UiSemanticRole::Slider);
	}

	void UiSlider::SetValue(const float value)
	{
		const float clamped{ Clamp01(value) };
		if (_value == clamped)
		{
			return;
		}
		_value = clamped;
		InvalidatePaint();
	}

	void UiSlider::SetValueInteractive(const float value)
	{
		const float clamped{ Clamp01(value) };
		if (_value == clamped)
		{
			return;
		}
		_value = clamped;
		InvalidatePaint();
		_onValueChanged.ExecuteIfBound(_value);
	}

	void UiSlider::SetStyle(const UiSliderStyle& style)
	{
		_style = style;
		InvalidateLayout();	// thumbRadius が高さに効く
	}

	void UiSlider::OnPointerEnter()
	{
		_hovered = true;
		InvalidatePaint();
	}

	void UiSlider::OnPointerLeave()
	{
		_hovered = false;
		InvalidatePaint();
	}

	void UiSlider::OnFocusChanged(const bool focused)
	{
		_focused = focused;
		InvalidatePaint();
	}

	bool UiSlider::OnNavAdjust(const int direction)
	{
		SetValueInteractive(_value + _navStep * static_cast<float>(direction));
		return true;	// 左右はフォーカス移動でなく値調整として消費
	}

	Vector2f UiSlider::MeasureContent(const UiConstraints& /*constraints*/)
	{
		return Vector2f{ 160.0f, _style.thumbRadius * 2.0f };
	}

	void UiSlider::UpdateValueFromPointer(const float x)
	{
		const UiRect& rect{ GetArrangedRect() };
		const float pad{ _style.thumbRadius };
		const float span{ rect.Width() - pad * 2.0f };
		if (span <= 0.0f)
		{
			return;
		}
		SetValueInteractive((x - rect.Left() - pad) / span);
	}

	bool UiSlider::OnPointerEvent(const UiPointerEvent& event)
	{
		switch (event.type)
		{
		case UiPointerEventType::Down:
			if (event.button == MouseButton::Left)
			{
				_dragging = true;
				UpdateValueFromPointer(event.position.GetX());
				return true;
			}
			break;
		case UiPointerEventType::Move:
			if (_dragging)
			{
				UpdateValueFromPointer(event.position.GetX());
				return true;
			}
			break;
		case UiPointerEventType::Up:
			if (event.button == MouseButton::Left && _dragging)
			{
				_dragging = false;
				return true;
			}
			break;
		default:
			break;
		}
		return false;
	}

	void UiSlider::PaintContent(UiPaintContext& context)
	{
		const UiRect& rect{ GetArrangedRect() };
		const bool enabled{ IsEnabledInHierarchy() };
		const float pad{ _style.thumbRadius };
		const float centerY{ rect.Center().GetY() };
		const float trackHalf{ _style.trackThickness * 0.5f };
		const UiRect track{ rect.Left() + pad, centerY - trackHalf, rect.Width() - pad * 2.0f, _style.trackThickness };

		const UiColor& trackColor{ enabled ? _style.track : _style.disabled };
		context.DrawList().AddRoundedRect(track, trackHalf, context.ApplyOpacity(trackColor.ToRgba8()));

		const float fillWidth{ track.Width() * _value };
		if (fillWidth > 0.0f && enabled)
		{
			context.DrawList().AddRoundedRect(
				UiRect{ track.Left(), track.Top(), fillWidth, track.Height() }, trackHalf,
				context.ApplyOpacity(_style.fill.ToRgba8()));
		}

		const float thumbX{ track.Left() + fillWidth };
		const UiColor& thumbColor{ enabled ? _style.thumb : _style.disabled };
		context.DrawList().AddRoundedRect(
			UiRect{ thumbX - _style.thumbRadius, centerY - _style.thumbRadius,
				_style.thumbRadius * 2.0f, _style.thumbRadius * 2.0f },
			_style.thumbRadius, context.ApplyOpacity(thumbColor.ToRgba8()));

		if (_focused)
		{
			context.DrawList().AddBorder(rect, 2.0f, context.ApplyOpacity(UiColor{ 1.0f, 1.0f, 1.0f, 0.8f }.ToRgba8()));
		}
	}
}
