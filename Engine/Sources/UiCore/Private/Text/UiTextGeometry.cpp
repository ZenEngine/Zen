#include <ZnUiCore/Text/UiTextGeometry.h>

namespace zen::ui
{
	namespace
	{
		struct LineSpan final
		{
			uint32_t firstGlyph{ 0 };
			uint32_t endGlyph{ 0 };		// exclusive
			uint32_t startOffset{ 0 };	// 行の先頭バイト
			uint32_t endOffset{ 0 };	// 行の終端バイト(次行の先頭 or textLength)
		};

		[[nodiscard]] LineSpan GetLineSpan(const UiShapedText& shaped, const uint32_t textLength, const uint32_t line) noexcept
		{
			LineSpan span{};
			if (line >= shaped.lines.Num())
			{
				span.startOffset = span.endOffset = textLength;
				return span;
			}
			const UiLineBox& box{ shaped.lines[line] };
			span.firstGlyph = box.firstGlyph;
			span.endGlyph = box.firstGlyph + box.glyphCount;
			span.startOffset = box.glyphCount > 0 ? shaped.clusterIndices[box.firstGlyph] : textLength;
			// 次の行の先頭クラスタが終端。最終行は textLength。
			span.endOffset = textLength;
			for (uint32_t next{ line + 1 }; next < shaped.lines.Num(); ++next)
			{
				if (shaped.lines[next].glyphCount > 0)
				{
					span.endOffset = shaped.clusterIndices[shaped.lines[next].firstGlyph];
					break;
				}
			}
			if (box.glyphCount == 0)
			{
				// 空行('\\n' 直後など): 前の行の終端=この行の先頭。
				span.startOffset = span.endOffset;
				for (uint32_t previous{ line }; previous-- > 0;)
				{
					if (shaped.lines[previous].glyphCount > 0)
					{
						const uint32_t lastGlyph{ shaped.lines[previous].firstGlyph + shaped.lines[previous].glyphCount - 1 };
						// 前行の最終クラスタの次(改行文字の直後)。改行文字は 1 バイトと仮定。
						span.startOffset = shaped.clusterIndices[lastGlyph] + 1;
						break;
					}
				}
				if (span.startOffset > span.endOffset)
				{
					span.startOffset = span.endOffset;
				}
			}
			return span;
		}

		/** 行内で byteOffset に対応するキャレット x。行の終端は最終グリフの送り末尾。 */
		[[nodiscard]] float CaretXOnLine(const UiShapedText& shaped, const LineSpan& span, const uint32_t byteOffset) noexcept
		{
			if (span.firstGlyph >= span.endGlyph)
			{
				return 0.0f;
			}
			for (uint32_t glyph{ span.firstGlyph }; glyph < span.endGlyph; ++glyph)
			{
				const uint32_t cluster{ shaped.clusterIndices[glyph] };
				const UiGlyphPlacement& placement{ shaped.placements[glyph] };
				if (cluster == byteOffset)
				{
					return placement.penX;
				}
				if (cluster > byteOffset)
				{
					// 直前のクラスタの内部(合字)。送り幅で按分する。
					if (glyph == span.firstGlyph)
					{
						return placement.penX;
					}
					const uint32_t previousCluster{ shaped.clusterIndices[glyph - 1] };
					const UiGlyphPlacement& previous{ shaped.placements[glyph - 1] };
					const uint32_t span2{ cluster - previousCluster };
					const float fraction{ span2 > 0 ? static_cast<float>(byteOffset - previousCluster) / static_cast<float>(span2) : 0.0f };
					return previous.penX + previous.advance * fraction;
				}
			}
			// 行末(最終クラスタの内部または終端)。
			const uint32_t last{ span.endGlyph - 1 };
			const UiGlyphPlacement& placement{ shaped.placements[last] };
			const uint32_t lastCluster{ shaped.clusterIndices[last] };
			const uint32_t clusterBytes{ span.endOffset > lastCluster ? span.endOffset - lastCluster : 1 };
			const uint32_t inside{ byteOffset > lastCluster ? byteOffset - lastCluster : 0 };
			const float fraction{ inside >= clusterBytes ? 1.0f : static_cast<float>(inside) / static_cast<float>(clusterBytes) };
			return placement.penX + placement.advance * fraction;
		}
	}

	uint32_t UiTextLineOfOffset(const UiShapedText& shaped, const uint32_t textLength, const uint32_t byteOffset) noexcept
	{
		const uint32_t lineCount{ static_cast<uint32_t>(shaped.lines.Num()) };
		if (lineCount == 0)
		{
			return 0;
		}
		for (uint32_t line{ 0 }; line < lineCount; ++line)
		{
			const LineSpan span{ GetLineSpan(shaped, textLength, line) };
			// 終端は「次の行の先頭」なので、最終行以外は [start, end) で判定する。
			const bool last{ line + 1 == lineCount };
			if (byteOffset < span.endOffset || (last && byteOffset >= span.startOffset))
			{
				return line;
			}
		}
		return lineCount - 1;
	}

	UiRect UiTextCaretRect(
		const UiShapedText& shaped, const uint32_t textLength, const uint32_t byteOffset, const float fallbackLineHeight) noexcept
	{
		if (shaped.lines.IsEmpty())
		{
			return UiRect{ 0.0f, 0.0f, 1.0f, fallbackLineHeight };
		}
		const uint32_t line{ UiTextLineOfOffset(shaped, textLength, byteOffset) };
		const UiLineBox& box{ shaped.lines[line] };
		const LineSpan span{ GetLineSpan(shaped, textLength, line) };
		const float x{ CaretXOnLine(shaped, span, byteOffset) };
		return UiRect{ x, box.top, 1.0f, box.height > 0.0f ? box.height : fallbackLineHeight };
	}

	uint32_t UiTextHitTest(const UiShapedText& shaped, const uint32_t textLength, const Vector2f point) noexcept
	{
		const uint32_t lineCount{ static_cast<uint32_t>(shaped.lines.Num()) };
		if (lineCount == 0)
		{
			return 0;
		}
		// y で行を選ぶ(上は先頭行、下は最終行へ吸着)。
		uint32_t line{ lineCount - 1 };
		for (uint32_t i{ 0 }; i < lineCount; ++i)
		{
			const UiLineBox& box{ shaped.lines[i] };
			if (point.GetY() < box.top + box.height)
			{
				line = i;
				break;
			}
		}
		const LineSpan span{ GetLineSpan(shaped, textLength, line) };
		if (span.firstGlyph >= span.endGlyph)
		{
			return span.startOffset;
		}
		for (uint32_t glyph{ span.firstGlyph }; glyph < span.endGlyph; ++glyph)
		{
			const UiGlyphPlacement& placement{ shaped.placements[glyph] };
			if (point.GetX() < placement.penX + placement.advance * 0.5f)
			{
				return shaped.clusterIndices[glyph];
			}
		}
		return span.endOffset;
	}

	void UiTextSelectionRects(
		const UiShapedText& shaped, const uint32_t textLength, uint32_t from, uint32_t to,
		const float fallbackLineHeight, TArray<UiRect>& out)
	{
		if (from > to)
		{
			const uint32_t swap{ from };
			from = to;
			to = swap;
		}
		if (from == to)
		{
			return;
		}
		const uint32_t lineCount{ static_cast<uint32_t>(shaped.lines.Num()) };
		for (uint32_t line{ 0 }; line < lineCount; ++line)
		{
			const LineSpan span{ GetLineSpan(shaped, textLength, line) };
			const uint32_t start{ from > span.startOffset ? from : span.startOffset };
			const uint32_t end{ to < span.endOffset ? to : span.endOffset };
			if (start >= end)
			{
				continue;
			}
			const UiLineBox& box{ shaped.lines[line] };
			const float x0{ CaretXOnLine(shaped, span, start) };
			const float x1{ CaretXOnLine(shaped, span, end) };
			out.Add(UiRect{ x0, box.top, x1 - x0, box.height > 0.0f ? box.height : fallbackLineHeight });
		}
	}
}
