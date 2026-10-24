#include <ZnUiCore/Paint/UiPaintContext.h>
#include <ZnUiCore/Widgets/UiScrollBar.h>

namespace zen::ui
{
	UiScrollBar::UiScrollBar()
	{
		SetVisibility(UiVisibility::Visible);
	}

	void UiScrollBar::SetOrientation(const UiStackDirection orientation)
	{
		if (_orientation == orientation)
		{
			return;
		}
		_orientation = orientation;
		InvalidateLayout();
	}

	void UiScrollBar::SetStyle(const UiScrollBarStyle& style)
	{
		_style = style;
		InvalidateLayout();
	}

	float UiScrollBar::GetMaxValue() const noexcept
	{
		const float max{ _contentLength - _viewportLength };
		return max > 0.0f ? max : 0.0f;
	}

	void UiScrollBar::UpdateVisibility()
	{
		if (!_autoHide)
		{
			return;
		}
		SetVisibility(GetMaxValue() > 0.0f ? UiVisibility::Visible : UiVisibility::Collapsed);
	}

	void UiScrollBar::SetRange(const float contentLength, const float viewportLength)
	{
		if (_contentLength == contentLength && _viewportLength == viewportLength)
		{
			return;
		}
		_contentLength = contentLength;
		_viewportLength = viewportLength;
		const float max{ GetMaxValue() };
		_value = _value > max ? max : _value;
		UpdateVisibility();
		InvalidatePaint();
	}

	void UiScrollBar::SetValue(const float value)
	{
		const float max{ GetMaxValue() };
		const float clamped{ value < 0.0f ? 0.0f : (value > max ? max : value) };
		if (_value == clamped)
		{
			return;
		}
		_value = clamped;
		InvalidatePaint();
	}

	void UiScrollBar::SetValueInteractive(const float value)
	{
		const float before{ _value };
		SetValue(value);
		if (_value != before)
		{
			_onScroll.ExecuteIfBound(_value);
		}
	}

	float UiScrollBar::TrackLength() const noexcept
	{
		return GetArrangedRect().size[Axis()];
	}

	float UiScrollBar::ThumbLength() const noexcept
	{
		if (_contentLength <= 0.0f)
		{
			return TrackLength();
		}
		const float ratio{ _viewportLength / _contentLength };
		const float length{ TrackLength() * (ratio < 1.0f ? ratio : 1.0f) };
		const float min{ _style.minThumbLength < TrackLength() ? _style.minThumbLength : TrackLength() };
		return length > min ? length : min;
	}

	UiRect UiScrollBar::GetThumbRect() const noexcept
	{
		const UiRect& rect{ GetArrangedRect() };
		const int32_t axis{ Axis() };
		const float max{ GetMaxValue() };
		const float travel{ TrackLength() - ThumbLength() };
		const float start{ max > 0.0f ? travel * (_value / max) : 0.0f };
		UiRect thumb{ rect };
		thumb.position[axis] = rect.position[axis] + start;
		thumb.size[axis] = ThumbLength();
		return thumb;
	}

	void UiScrollBar::OnPointerEnter()
	{
		_hovered = true;
		InvalidatePaint();
	}

	void UiScrollBar::OnPointerLeave()
	{
		_hovered = false;
		InvalidatePaint();
	}

	Vector2f UiScrollBar::MeasureContent(const UiConstraints& /*constraints*/)
	{
		return _orientation == UiStackDirection::Vertical
			? Vector2f{ _style.thickness, 0.0f }
			: Vector2f{ 0.0f, _style.thickness };
	}

	bool UiScrollBar::OnPointerEvent(const UiPointerEvent& event)
	{
		const int32_t axis{ Axis() };
		switch (event.type)
		{
		case UiPointerEventType::Down:
		{
			if (event.button != MouseButton::Left)
			{
				return false;
			}
			const UiRect thumb{ GetThumbRect() };
			if (thumb.Contains(event.position))
			{
				_dragging = true;
				_dragGrabOffset = event.position[axis] - thumb.position[axis];
			}
			else
			{
				// トラッククリック: ページ送り(つまみの前=戻る、後=進む)。
				const float page{ _viewportLength > 0.0f ? _viewportLength : ThumbLength() };
				SetValueInteractive(event.position[axis] < thumb.position[axis] ? _value - page : _value + page);
			}
			InvalidatePaint();
			return true;
		}
		case UiPointerEventType::Move:
		{
			if (!_dragging)
			{
				return false;
			}
			const float travel{ TrackLength() - ThumbLength() };
			if (travel <= 0.0f)
			{
				return true;
			}
			const float start{ event.position[axis] - _dragGrabOffset - GetArrangedRect().position[axis] };
			SetValueInteractive(GetMaxValue() * (start / travel));
			return true;
		}
		case UiPointerEventType::Up:
			if (event.button == MouseButton::Left && _dragging)
			{
				_dragging = false;
				InvalidatePaint();
				return true;
			}
			return false;
		default:
			return false;
		}
	}

	void UiScrollBar::PaintContent(UiPaintContext& context)
	{
		const UiRect& rect{ GetArrangedRect() };
		const float radius{ _style.thickness * 0.5f };
		context.DrawList().AddRoundedRect(rect, radius, context.ApplyOpacity(ToVertexColor(_style.track)));
		if (GetMaxValue() <= 0.0f && _autoHide)
		{
			return;
		}
		const LinearColor& color{ _dragging ? _style.thumbDragging : (_hovered ? _style.thumbHovered : _style.thumb) };
		context.DrawList().AddRoundedRect(GetThumbRect(), radius, context.ApplyOpacity(ToVertexColor(color)));
	}
}
