#include <ZnUiCore/Text/UiUnicode.h>

namespace zen::ui
{
	namespace
	{
		[[nodiscard]] bool IsContinuation(const char8_t byte) noexcept
		{
			return (static_cast<uint8_t>(byte) & 0xC0u) == 0x80u;
		}

		[[nodiscard]] bool InRange(const uint32_t value, const uint32_t low, const uint32_t high) noexcept
		{
			return value >= low && value <= high;
		}

		/** 結合記号(Mn/Mc の実用部分集合)+ かな濁点/半濁点 + 異体字セレクタ。 */
		[[nodiscard]] bool IsGraphemeExtend(const uint32_t cp) noexcept
		{
			return InRange(cp, 0x0300, 0x036F)		// Combining Diacritical Marks
				|| InRange(cp, 0x0483, 0x0489)
				|| InRange(cp, 0x0591, 0x05BD)
				|| InRange(cp, 0x0610, 0x061A)
				|| InRange(cp, 0x064B, 0x065F)
				|| InRange(cp, 0x0E31, 0x0E3A) || InRange(cp, 0x0E47, 0x0E4E)	// Thai marks
				|| InRange(cp, 0x1AB0, 0x1AFF)
				|| InRange(cp, 0x1DC0, 0x1DFF)
				|| cp == 0x200C							// ZWNJ
				|| InRange(cp, 0x20D0, 0x20FF)
				|| InRange(cp, 0x3099, 0x309A)			// かな濁点/半濁点(結合)
				|| InRange(cp, 0xFE00, 0xFE0F)			// Variation Selectors
				|| InRange(cp, 0xFE20, 0xFE2F)
				|| InRange(cp, 0x1F3FB, 0x1F3FF)		// Emoji modifiers(肌色)
				|| InRange(cp, 0xE0100, 0xE01EF);		// Variation Selectors Supplement
		}

		[[nodiscard]] bool IsRegionalIndicator(const uint32_t cp) noexcept
		{
			return InRange(cp, 0x1F1E6, 0x1F1FF);
		}
	}

	uint32_t UiDecodeUtf8(const StringView text, std::size_t& offset) noexcept
	{
		const std::size_t length{ text.Len() };
		if (offset >= length)
		{
			return 0;
		}
		const uint8_t lead{ static_cast<uint8_t>(text[offset]) };
		if (lead < 0x80u)
		{
			++offset;
			return lead;
		}
		uint32_t codePoint{ 0 };
		std::size_t extra{ 0 };
		uint32_t minimum{ 0 };
		if ((lead & 0xE0u) == 0xC0u) { codePoint = lead & 0x1Fu; extra = 1; minimum = 0x80; }
		else if ((lead & 0xF0u) == 0xE0u) { codePoint = lead & 0x0Fu; extra = 2; minimum = 0x800; }
		else if ((lead & 0xF8u) == 0xF0u) { codePoint = lead & 0x07u; extra = 3; minimum = 0x10000; }
		else
		{
			++offset;	// 孤立した継続バイト / 不正な先頭バイト
			return kUiReplacementCharacter;
		}
		for (std::size_t i{ 1 }; i <= extra; ++i)
		{
			if (offset + i >= length || !IsContinuation(text[offset + i]))
			{
				++offset;
				return kUiReplacementCharacter;
			}
			codePoint = (codePoint << 6) | (static_cast<uint8_t>(text[offset + i]) & 0x3Fu);
		}
		// 冗長表現・サロゲート・範囲外は不正。
		if (codePoint < minimum || codePoint > 0x10FFFFu || InRange(codePoint, 0xD800, 0xDFFF))
		{
			++offset;
			return kUiReplacementCharacter;
		}
		offset += extra + 1;
		return codePoint;
	}

	std::size_t UiEncodeUtf8(uint32_t codePoint, char8_t* const out) noexcept
	{
		if (codePoint > 0x10FFFFu || InRange(codePoint, 0xD800, 0xDFFF))
		{
			codePoint = kUiReplacementCharacter;
		}
		if (codePoint < 0x80u)
		{
			out[0] = static_cast<char8_t>(codePoint);
			return 1;
		}
		if (codePoint < 0x800u)
		{
			out[0] = static_cast<char8_t>(0xC0u | (codePoint >> 6));
			out[1] = static_cast<char8_t>(0x80u | (codePoint & 0x3Fu));
			return 2;
		}
		if (codePoint < 0x10000u)
		{
			out[0] = static_cast<char8_t>(0xE0u | (codePoint >> 12));
			out[1] = static_cast<char8_t>(0x80u | ((codePoint >> 6) & 0x3Fu));
			out[2] = static_cast<char8_t>(0x80u | (codePoint & 0x3Fu));
			return 3;
		}
		out[0] = static_cast<char8_t>(0xF0u | (codePoint >> 18));
		out[1] = static_cast<char8_t>(0x80u | ((codePoint >> 12) & 0x3Fu));
		out[2] = static_cast<char8_t>(0x80u | ((codePoint >> 6) & 0x3Fu));
		out[3] = static_cast<char8_t>(0x80u | (codePoint & 0x3Fu));
		return 4;
	}

	bool UiIsWordChar(const uint32_t cp) noexcept
	{
		if (cp == '_' || InRange(cp, '0', '9') || InRange(cp, 'A', 'Z') || InRange(cp, 'a', 'z'))
		{
			return true;
		}
		if (cp < 0x80u || UiIsWhitespace(cp) || UiIsCjk(cp))
		{
			return false;	// ASCII 記号・空白・CJK(CJK は 1 文字=1 語として扱う)
		}
		// 非 ASCII の文字類(ラテン拡張・キリル等)は単語構成とみなす。一般句読点は除く。
		return !InRange(cp, 0x2000, 0x206F) && !InRange(cp, 0x3000, 0x303F);
	}

	std::size_t UiAlignToCodePoint(const StringView text, std::size_t offset) noexcept
	{
		if (offset > text.Len())
		{
			return text.Len();
		}
		while (offset > 0 && offset < text.Len() && IsContinuation(text[offset]))
		{
			--offset;
		}
		return offset;
	}

	std::size_t UiNextGraphemeBoundary(const StringView text, std::size_t offset) noexcept
	{
		const std::size_t length{ text.Len() };
		offset = UiAlignToCodePoint(text, offset);
		if (offset >= length)
		{
			return length;
		}
		uint32_t previous{ UiDecodeUtf8(text, offset) };
		// CR LF は 1 単位。
		if (previous == '\r' && offset < length && text[offset] == u8'\n')
		{
			return offset + 1;
		}
		while (offset < length)
		{
			std::size_t next{ offset };
			const uint32_t current{ UiDecodeUtf8(text, next) };
			const bool joinedByZwj{ previous == 0x200D };
			const bool regionalPair{ IsRegionalIndicator(previous) && IsRegionalIndicator(current) };
			if (IsGraphemeExtend(current) || current == 0x200D || joinedByZwj || regionalPair)
			{
				// 地域指示記号はペアで 1 単位(3 つ目からは新しい単位)。
				previous = regionalPair ? 0 : current;
				offset = next;
				continue;
			}
			break;
		}
		return offset;
	}

	std::size_t UiPrevGraphemeBoundary(const StringView text, const std::size_t offset) noexcept
	{
		const std::size_t aligned{ UiAlignToCodePoint(text, offset) };
		if (aligned == 0)
		{
			return 0;
		}
		// 境界上の位置からは「1 つ前の境界」、コードポイント/クラスタの途中からは「それを含む
		// クラスタの先頭」を返す。単純で確実な方法として先頭から境界を辿る(テキストは短い想定。
		// 長文のキャレット移動が問題になったら、直前数十バイトからの再同期に置き換える)。
		const bool interior{ aligned != offset };
		std::size_t boundary{ 0 };
		for (;;)
		{
			const std::size_t next{ UiNextGraphemeBoundary(text, boundary) };
			if (next == boundary || next > aligned || (next == aligned && !interior))
			{
				break;
			}
			boundary = next;
		}
		return boundary;
	}

	bool UiIsWhitespace(const uint32_t cp) noexcept
	{
		return cp == ' ' || cp == '\t' || cp == 0x3000 || cp == 0x00A0 || InRange(cp, 0x2000, 0x200A) || cp == 0x205F;
	}

	bool UiIsCjk(const uint32_t cp) noexcept
	{
		return InRange(cp, 0x2E80, 0x2FDF)		// CJK 部首
			|| InRange(cp, 0x3000, 0x303F)		// CJK 記号と句読点
			|| InRange(cp, 0x3040, 0x30FF)		// ひらがな・カタカナ
			|| InRange(cp, 0x3100, 0x31FF)
			|| InRange(cp, 0x3400, 0x4DBF)		// 拡張 A
			|| InRange(cp, 0x4E00, 0x9FFF)		// 統合漢字
			|| InRange(cp, 0xAC00, 0xD7AF)		// ハングル
			|| InRange(cp, 0xF900, 0xFAFF)
			|| InRange(cp, 0xFF00, 0xFFEF)		// 全角・半角形
			|| InRange(cp, 0x20000, 0x2FA1F);	// 拡張 B 以降
	}

	bool UiIsNoLineStart(const uint32_t cp) noexcept
	{
		switch (cp)
		{
		case 0x3001: case 0x3002: case 0xFF0C: case 0xFF0E: case 0xFF1A: case 0xFF1B: case 0xFF01: case 0xFF1F:	// 、。，．：；！？
		case 0x3009: case 0x300B: case 0x300D: case 0x300F: case 0x3011: case 0x3015: case 0x3017: case 0x3019: case 0x301B:	// 閉じ括弧
		case 0xFF09: case 0xFF3D: case 0xFF5D: case 0xFF60:
		case 0x30FC: case 0x30FB: case 0x309B: case 0x309C: case 0x30FD: case 0x30FE: case 0x309D: case 0x309E:	// ー・゛゜ヽヾゝゞ
		case 0x3005: case 0x3041: case 0x3043: case 0x3045: case 0x3047: case 0x3049: case 0x3063: case 0x3083:	// 々 小書きかな
		case 0x3085: case 0x3087: case 0x308E: case 0x30A1: case 0x30A3: case 0x30A5: case 0x30A7: case 0x30A9:
		case 0x30C3: case 0x30E3: case 0x30E5: case 0x30E7: case 0x30EE: case 0x30F5: case 0x30F6:
		case ')': case ']': case '}': case ',': case '.': case ':': case ';': case '!': case '?':
			return true;
		default:
			return false;
		}
	}

	bool UiIsNoLineEnd(const uint32_t cp) noexcept
	{
		switch (cp)
		{
		case 0x3008: case 0x300A: case 0x300C: case 0x300E: case 0x3010: case 0x3014: case 0x3016: case 0x3018: case 0x301A:
		case 0xFF08: case 0xFF3B: case 0xFF5B: case 0xFF5F:
		case '(': case '[': case '{':
			return true;
		default:
			return false;
		}
	}

	bool UiIsLineBreakOpportunity(const uint32_t previous, const uint32_t current) noexcept
	{
		if (previous == 0)
		{
			return false;	// 行頭
		}
		if (UiIsWhitespace(current))
		{
			return false;	// 空白の前では折り返さない(空白は行末に残す)
		}
		if (UiIsWhitespace(previous))
		{
			return true;
		}
		if (UiIsNoLineStart(current) || UiIsNoLineEnd(previous))
		{
			return false;	// 禁則
		}
		return UiIsCjk(previous) || UiIsCjk(current);
	}
}
