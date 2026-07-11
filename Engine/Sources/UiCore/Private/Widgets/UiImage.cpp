#include <ZnUiCore/Paint/UiPaintContext.h>
#include <ZnUiCore/Widgets/UiImage.h>

namespace zen::ui
{
	void UiImage::SetTexture(const uint32_t texture)
	{
		if (_texture == texture)
		{
			return;
		}
		_texture = texture;
		InvalidatePaint();
	}

	void UiImage::SetTint(const UiColor& tint)
	{
		if (_tint == tint)
		{
			return;
		}
		_tint = tint;
		InvalidatePaint();
	}

	void UiImage::SetNineSlice(const UiMargin& slice)
	{
		if (_nineSlice == slice)
		{
			return;
		}
		_nineSlice = slice;
		InvalidatePaint();
	}

	void UiImage::SetCornerRadius(const float radius)
	{
		if (_cornerRadius == radius)
		{
			return;
		}
		_cornerRadius = radius;
		InvalidatePaint();
	}

	void UiImage::PaintContent(UiPaintContext& context)
	{
		if (_tint.a <= 0.0f)
		{
			return;
		}
		const UiRect& rect{ GetArrangedRect() };
		const uint32_t color{ context.ApplyOpacity(_tint.ToRgba8()) };
		if (_texture == kNoTexture)
		{
			if (_cornerRadius > 0.0f)
			{
				context.DrawList().AddRoundedRect(rect, _cornerRadius, color);
			}
			else
			{
				context.DrawList().AddRect(rect, color);
			}
		}
		else
		{
			context.DrawList().AddImage(rect, _texture, UiRect{ 0.0f, 0.0f, 1.0f, 1.0f }, color);
		}
	}
}
