#include <ZnUiCore/Paint/UiPaintContext.h>
#include <ZnUiCore/Widgets/UiSplitter.h>

namespace zen::ui
{
	UiSplitter::UiSplitter()
	{
		SetVisibility(UiVisibility::Visible);	// 仕切り(子の隙間)は自分が受ける
	}

	void UiSplitter::SetOrientation(const UiStackDirection orientation)
	{
		if (_orientation == orientation)
		{
			return;
		}
		_orientation = orientation;
		InvalidateLayout();
	}

	void UiSplitter::SetFirstLength(const float length)
	{
		if (_firstLength == length)
		{
			return;
		}
		_firstLength = length;
		InvalidateLayout();
	}

	void UiSplitter::SetMinLengths(const float first, const float second)
	{
		_minFirst = first;
		_minSecond = second;
		InvalidateLayout();
	}

	void UiSplitter::SetStyle(const UiSplitterStyle& style)
	{
		_style = style;
		InvalidateLayout();
	}

	float UiSplitter::ClampFirst(const float length, const float total) const noexcept
	{
		const float maxFirst{ total - _style.thickness - _minSecond };
		float clamped{ length };
		if (clamped > maxFirst)
		{
			clamped = maxFirst;
		}
		if (clamped < _minFirst)
		{
			clamped = _minFirst;
		}
		return clamped > 0.0f ? clamped : 0.0f;
	}

	UiRect UiSplitter::GetDividerRect() const noexcept
	{
		const UiRect& rect{ GetArrangedRect() };
		const int32_t axis{ Axis() };
		UiRect divider{ rect };
		divider.position[axis] = rect.position[axis] + ClampFirst(_firstLength, rect.size[axis]);
		divider.size[axis] = _style.thickness;
		return divider;
	}

	CursorShape UiSplitter::GetCursorShape() const noexcept
	{
		if (_dragging || _hovered)
		{
			return _orientation == UiStackDirection::Horizontal ? CursorShape::ResizeEW : CursorShape::ResizeNS;
		}
		return CursorShape::Arrow;
	}

	void UiSplitter::OnPointerEnter()
	{
		_hovered = true;
		InvalidatePaint();
	}

	void UiSplitter::OnPointerLeave()
	{
		_hovered = false;
		InvalidatePaint();
	}

	Vector2f UiSplitter::MeasureContent(const UiConstraints& constraints)
	{
		const int32_t axis{ Axis() };
		const int32_t cross{ 1 - axis };
		Vector2f total{};
		total[axis] = _style.thickness;
		for (std::size_t i{ 0 }; i < _children.Num() && i < 2; ++i)
		{
			UiWidget& child{ *_children[i] };
			Vector2f childMax{ constraints.max };
			if (i == 0)
			{
				childMax[axis] = _firstLength;
			}
			else if (childMax[axis] != kUiUnbounded)
			{
				const float rest{ childMax[axis] - _firstLength - _style.thickness };
				childMax[axis] = rest > 0.0f ? rest : 0.0f;
			}
			const Vector2f size{ child.Measure(UiConstraints::Loose(childMax)) };
			total[axis] += i == 0 ? _firstLength : size[axis];
			total[cross] = total[cross] > size[cross] ? total[cross] : size[cross];
		}
		return total;
	}

	void UiSplitter::ArrangeContent(const UiRect& finalRect)
	{
		const int32_t axis{ Axis() };
		const float first{ ClampFirst(_firstLength, finalRect.size[axis]) };
		if (_children.Num() > 0)
		{
			UiRect rect{ finalRect };
			rect.size[axis] = first;
			_children[0]->Arrange(rect.Deflate(_children[0]->GetLayoutParams().margin));
		}
		if (_children.Num() > 1)
		{
			UiRect rect{ finalRect };
			rect.position[axis] += first + _style.thickness;
			const float rest{ finalRect.size[axis] - first - _style.thickness };
			rect.size[axis] = rest > 0.0f ? rest : 0.0f;
			_children[1]->Arrange(rect.Deflate(_children[1]->GetLayoutParams().margin));
		}
	}

	void UiSplitter::PaintPostChildren(UiPaintContext& context)
	{
		const LinearColor& color{ _dragging || _hovered ? _style.dividerHovered : _style.divider };
		context.DrawList().AddRect(GetDividerRect(), context.ApplyOpacity(ToVertexColor(color)));
	}

	bool UiSplitter::OnPointerEvent(const UiPointerEvent& event)
	{
		const int32_t axis{ Axis() };
		switch (event.type)
		{
		case UiPointerEventType::Down:
			if (event.button == MouseButton::Left && GetDividerRect().Contains(event.position))
			{
				_dragging = true;
				_dragGrabOffset = event.position[axis] - GetDividerRect().position[axis];
				InvalidatePaint();
				return true;
			}
			return false;
		case UiPointerEventType::Move:
		{
			if (!_dragging)
			{
				return false;
			}
			const UiRect& rect{ GetArrangedRect() };
			const float length{ ClampFirst(event.position[axis] - _dragGrabOffset - rect.position[axis], rect.size[axis]) };
			if (length != _firstLength)
			{
				_firstLength = length;
				InvalidateLayout();
				_onResized.ExecuteIfBound(_firstLength);
			}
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
}
