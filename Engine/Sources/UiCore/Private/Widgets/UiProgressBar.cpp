#include <ZnUiCore/Paint/UiColor.h>
#include <ZnUiCore/Geometry/UiGeometry.h>
#include <ZnUiCore/Paint/UiPaintContext.h>
#include <ZnUiCore/Widgets/UiProgressBar.h>

namespace zen::ui
{
	void UiProgressBar::SetFill(const float fill)
	{
		const float clamped{ fill < 0.0f ? 0.0f : (fill > 1.0f ? 1.0f : fill) };
		SetAnimatedValue(_fill, Span<const float>{ &clamped, 1 }, kFillProperty, /*affectsLayout*/ false);
	}

	void UiProgressBar::SetFillColor(const UiColor& color)
	{
		if (_fillColor == color)
		{
			return;
		}
		_fillColor = color;
		InvalidatePaint();
	}

	void UiProgressBar::SetBackgroundColor(const UiColor& color)
	{
		if (_backgroundColor == color)
		{
			return;
		}
		_backgroundColor = color;
		InvalidatePaint();
	}

	void UiProgressBar::SetCornerRadius(const float radius)
	{
		if (_cornerRadius == radius)
		{
			return;
		}
		_cornerRadius = radius;
		InvalidatePaint();
	}

	void UiProgressBar::PaintContent(UiPaintContext& context)
	{
		const UiRect& rect{ GetArrangedRect() };
		if (_backgroundColor.a > 0.0f)
		{
			context.DrawList().AddRoundedRect(rect, _cornerRadius, context.ApplyOpacity(_backgroundColor.ToRgba8()));
		}
		const float fill{ _fill.AsFloat() };
		if (fill > 0.0f && _fillColor.a > 0.0f)
		{
			const UiRect fillRect{ rect.position, Vector2f{ rect.Width() * fill, rect.Height() } };
			context.DrawList().AddRoundedRect(fillRect, _cornerRadius, context.ApplyOpacity(_fillColor.ToRgba8()));
		}
	}
}
