#include <ZnCore/Strings/String.h>
#include <ZnUiCore/Paint/UiColor.h>
#include <ZnCore/Math/Vector2.h>
#include <ZnUiCore/Layout/UiLayoutTypes.h>
#include <ZnUiCore/Geometry/UiGeometry.h>
#include <ZnUiCore/Text/UiFontProvider.h>
#include <ZnUiCore/Paint/UiPaintContext.h>
#include <ZnUiCore/UiRoot.h>
#include <ZnUiCore/Widgets/UiTextBlock.h>
#include <cstdint>

namespace zen::ui
{
	void UiTextBlock::SetText(const StringView text)
	{
		if (_text.Equals(text))
		{
			return;
		}
		_text = text;
		_shapeDirty = true;
		InvalidateLayout();
	}

	void UiTextBlock::SetFontSize(const float size)
	{
		if (_font.size == size)
		{
			return;
		}
		_font.size = size;
		_shapeDirty = true;
		InvalidateLayout();
	}

	void UiTextBlock::SetColor(const UiColor& color)
	{
		if (_color == color)
		{
			return;
		}
		_color = color;
		InvalidatePaint();
	}

	Vector2f UiTextBlock::MeasureContent(const UiConstraints& constraints)
	{
		IUiFontProvider* const provider{ GetRoot() != nullptr ? GetRoot()->GetFontProvider() : nullptr };
		if (provider == nullptr || _text.IsEmpty())
		{
			return Vector2f{ 0.0f, _text.IsEmpty() ? 0.0f : _font.size };
		}
		const float wrapWidth{ constraints.HasBoundedWidth() ? constraints.max.GetX() : kUiUnbounded };
		return provider->MeasureText(_text.ToView(), _font, wrapWidth);
	}

	void UiTextBlock::PaintContent(UiPaintContext& context)
	{
		IUiFontProvider* const provider{ context.FontProvider() };
		if (_text.IsEmpty() || provider == nullptr)
		{
			return;
		}

		const UiRect& rect{ GetArrangedRect() };
		const float wrapWidth{ rect.Width() > 0.0f ? rect.Width() : kUiUnbounded };
		// 世代不一致 = アトラス再パックで過去の UV が無効(他のテキストが新グリフを要求した場合も起きる)。
		if (_shapeDirty || wrapWidth != _shapedWrapWidth || provider->GetGlyphCacheVersion() != _shapedFontVersion)
		{
			// Shape 自体が新グリフ要求でアトラスを成長させ、序盤に写した UV が古くなることがある。
			// 世代が動かなくなるまでやり直す(2回目以降は全グリフ確保済みなのですぐ収束する)。
			for (int attempt{ 0 }; attempt < 3; ++attempt)
			{
				const uint32_t versionBefore{ provider->GetGlyphCacheVersion() };
				provider->Shape(_text.ToView(), _font, wrapWidth, _shaped);
				_shapedFontVersion = provider->GetGlyphCacheVersion();
				if (_shapedFontVersion == versionBefore)
				{
					break;
				}
			}
			_shapedWrapWidth = wrapWidth;
			_shapeDirty = false;
		}

		const uint32_t color{ context.ApplyOpacity(_color.ToRgba8()) };
		for (const UiTextRun& run : _shaped.runs)
		{
			context.DrawList().AddGlyphRun(
				Span<const UiGlyphQuad>{ run.glyphs.GetData(), run.glyphs.Num() },
				rect.position, color, run.atlasTexture);
		}
	}
}
