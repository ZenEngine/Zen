#pragma once

#include <ZnUiCore/Text/UiFontProvider.h>

namespace zen::ui
{
	/**
	* テスト用の決定的な等幅フォント: 1バイト = size*0.5 幅、高さ = size。
	* 折返しはしない(レイアウトテストを単純に保つ)。
	*/
	class FakeFontProvider final : public IUiFontProvider
	{
	public:
		static constexpr float kAdvanceScale{ 0.5f };

		int shapeCount{ 0 };		// テスト観測用
		uint32_t version{ 0 };		// グリフキャッシュ世代(テストから手動で進める)

		[[nodiscard]] uint32_t GetGlyphCacheVersion() override
		{
			return version;
		}

		void Shape(const StringView text, const UiFontDesc& font, const float /*wrapWidth*/, UiShapedText& out) override
		{
			++shapeCount;
			out.Reset();
			const float advance{ font.size * kAdvanceScale };
			UiTextRun& run{ out.runs.Emplace() };
			float x{ 0.0f };
			for (std::size_t i{ 0 }; i < text.Len(); ++i)
			{
				run.glyphs.Add(UiGlyphQuad{ UiRect{ x, 0.0f, advance, font.size }, UiRect{} });
				out.clusterIndices.Add(static_cast<uint32_t>(i));
				out.placements.Add(UiGlyphPlacement{ x, advance, 0 });
				x += advance;
			}
			out.lines.Add(UiLineBox{ 0.0f, font.size, font.size * 0.8f, 0, static_cast<uint32_t>(text.Len()) });
			out.size = Vector2f{ x, font.size };
		}

		[[nodiscard]] Vector2f MeasureText(const StringView text, const UiFontDesc& font, const float /*wrapWidth*/) override
		{
			return Vector2f{ font.size * kAdvanceScale * static_cast<float>(text.Len()), font.size };
		}
	};
}
