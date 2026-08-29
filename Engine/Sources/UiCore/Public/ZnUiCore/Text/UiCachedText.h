#pragma once

#include <ZnCore/Strings/String.h>
#include <ZnUiCore/Paint/UiPaintContext.h>
#include <ZnUiCore/Text/UiFontProvider.h>

namespace zen::ui
{
	/**
	* 単発ラベル用の整形キャッシュ(メニュー項目・ツールチップなど、UiTextBlock を持つほどでない場面)。
	* テキスト/フォント/折返し幅/グリフ世代のいずれかが変わった時だけ再整形する。
	*/
	struct UiCachedText final
	{
		String text;
		UiShapedText shaped;
		UiFontDesc shapedFont{};
		float shapedWrapWidth{ -1.0f };
		uint32_t shapedFontVersion{ 0 };
		bool dirty{ true };

		void Set(const StringView value)
		{
			if (!text.Equals(value))
			{
				text = value;
				dirty = true;
			}
		}

		/** 必要なら整形し直す(アトラス成長で世代が動いたら収束するまでやり直す)。 */
		void Ensure(IUiFontProvider& provider, const UiFontDesc& font, const float wrapWidth)
		{
			if (!dirty && wrapWidth == shapedWrapWidth && font == shapedFont
				&& provider.GetGlyphCacheVersion() == shapedFontVersion)
			{
				return;
			}
			for (int attempt{ 0 }; attempt < 3; ++attempt)
			{
				const uint32_t before{ provider.GetGlyphCacheVersion() };
				provider.Shape(text.ToView(), font, wrapWidth, shaped);
				shapedFontVersion = provider.GetGlyphCacheVersion();
				if (shapedFontVersion == before)
				{
					break;
				}
			}
			shapedFont = font;
			shapedWrapWidth = wrapWidth;
			dirty = false;
		}

		[[nodiscard]] Vector2f Measure(IUiFontProvider* const provider, const UiFontDesc& font, const float wrapWidth) const
		{
			if (provider == nullptr || text.IsEmpty())
			{
				return Vector2f{ 0.0f, text.IsEmpty() ? 0.0f : font.size };
			}
			return provider->MeasureText(text.ToView(), font, wrapWidth);
		}

		void Paint(UiPaintContext& context, const Vector2f origin, const uint32_t color) const
		{
			for (const UiTextRun& run : shaped.runs)
			{
				context.DrawList().AddGlyphRun(
					Span<const UiGlyphQuad>{ run.glyphs.GetData(), run.glyphs.Num() }, origin, color, run.atlasTexture);
			}
		}
	};
}
