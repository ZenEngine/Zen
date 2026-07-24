#include <ZnCore/Math/Vector2.h>
#include <ZnUiCore/Paint/UiColor.h>
#include <ZnUiCore/Geometry/UiGeometry.h>
#include <ZnUiCore/Paint/UiDrawList.h>
#include <ZnUiCore/Paint/UiPaintContext.h>
#include <ZnUiCore/Widgets/UiImage.h>
#include <cstdint>

namespace zen::ui
{
	void UiImage::SetTexture(const uint32_t texture, const Vector2f textureSize)
	{
		if (_texture == texture && _textureSize == textureSize)
		{
			return;
		}
		_texture = texture;
		_textureSize = textureSize;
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

	void UiImage::SetGradient(const UiColor& start, const UiColor& end, const bool vertical)
	{
		if (_hasGradient && _gradientStart == start && _gradientEnd == end && _gradientVertical == vertical)
		{
			return;
		}
		_gradientStart = start;
		_gradientEnd = end;
		_gradientVertical = vertical;
		_hasGradient = true;
		InvalidatePaint();
	}

	void UiImage::ClearGradient()
	{
		if (!_hasGradient)
		{
			return;
		}
		_hasGradient = false;
		InvalidatePaint();
	}

	void UiImage::PaintContent(UiPaintContext& context)
	{
		const UiRect& rect{ GetArrangedRect() };

		if (_texture != kNoTexture)
		{
			const uint32_t tint{ context.ApplyOpacity(_tint.ToRgba8()) };
			// 9-slice(分割幅とテクスチャ寸法が揃っているときのみ。角は原寸のまま辺だけ伸びる)。
			const bool nineSlice{ _textureSize.GetX() > 0.0f && _textureSize.GetY() > 0.0f
				&& (_nineSlice.Horizontal() > 0.0f || _nineSlice.Vertical() > 0.0f) };
			if (nineSlice)
			{
				context.DrawList().AddNineSlice(rect, _texture, _textureSize, _nineSlice, tint);
			}
			else
			{
				context.DrawList().AddImage(rect, _texture, UiRect{ 0.0f, 0.0f, 1.0f, 1.0f }, tint);
			}
			return;
		}

		if (_hasGradient)
		{
			context.DrawList().AddGradientRect(rect, UiGradient{
				context.ApplyOpacity(_gradientStart.ToRgba8()),
				context.ApplyOpacity(_gradientEnd.ToRgba8()),
				_gradientVertical });
			return;
		}

		if (_tint.a <= 0.0f)
		{
			return;
		}
		const uint32_t color{ context.ApplyOpacity(_tint.ToRgba8()) };
		if (_cornerRadius > 0.0f)
		{
			context.DrawList().AddRoundedRect(rect, _cornerRadius, color);
		}
		else
		{
			context.DrawList().AddRect(rect, color);
		}
	}
}
