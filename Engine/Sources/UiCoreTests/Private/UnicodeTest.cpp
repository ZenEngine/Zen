#include <ZnUiCore/Text/UiUnicode.h>
#include <gtest/gtest.h>

namespace
{
	using namespace zen;
	using namespace zen::ui;

	TEST(UiUnicodeTest, DecodesAsciiAndMultibyte)
	{
		const StringView text{ u8"aあ😀" };	// 1 + 3 + 4 バイト
		std::size_t offset{ 0 };
		EXPECT_EQ(UiDecodeUtf8(text, offset), 'a');
		EXPECT_EQ(offset, 1u);
		EXPECT_EQ(UiDecodeUtf8(text, offset), 0x3042u);
		EXPECT_EQ(offset, 4u);
		EXPECT_EQ(UiDecodeUtf8(text, offset), 0x1F600u);
		EXPECT_EQ(offset, 8u);
		EXPECT_EQ(UiDecodeUtf8(text, offset), 0u);	// 末尾
		EXPECT_EQ(offset, 8u);
	}

	TEST(UiUnicodeTest, InvalidSequencesBecomeReplacementAndAdvance)
	{
		const char8_t bytes[]{ 0x80, 0xE3, 0x81, 'x', 0xF0, 0x9F, 0 };	// 孤立継続 / 途切れ 3 バイト / 途切れ 4 バイト
		const StringView text{ bytes };
		std::size_t offset{ 0 };
		EXPECT_EQ(UiDecodeUtf8(text, offset), kUiReplacementCharacter);
		EXPECT_EQ(offset, 1u);
		EXPECT_EQ(UiDecodeUtf8(text, offset), kUiReplacementCharacter);
		EXPECT_EQ(offset, 2u);
		// 0x81 も孤立継続として 1 バイト進む → 'x'
		EXPECT_EQ(UiDecodeUtf8(text, offset), kUiReplacementCharacter);
		EXPECT_EQ(UiDecodeUtf8(text, offset), 'x');
		EXPECT_EQ(UiDecodeUtf8(text, offset), kUiReplacementCharacter);
		EXPECT_EQ(UiDecodeUtf8(text, offset), kUiReplacementCharacter);
		EXPECT_EQ(offset, text.Len());
	}

	TEST(UiUnicodeTest, GraphemeBoundariesKeepCombiningMarksTogether)
	{
		// "e" + 結合アキュート(U+0301) + "か" + 濁点(U+3099) + ZWJ 絵文字列 + 地域指示記号ペア
		const StringView text{ u8"éが👨‍👩🇯🇵z" };
		std::size_t offset{ 0 };
		offset = UiNextGraphemeBoundary(text, offset);
		EXPECT_EQ(offset, 3u);	// e + U+0301(2 バイト)
		offset = UiNextGraphemeBoundary(text, offset);
		EXPECT_EQ(offset, 9u);	// か(3) + U+3099(3)
		offset = UiNextGraphemeBoundary(text, offset);
		EXPECT_EQ(offset, 9u + 4 + 3 + 4);	// 👨 ZWJ 👩
		offset = UiNextGraphemeBoundary(text, offset);
		EXPECT_EQ(offset, 20u + 8);	// 🇯🇵
		offset = UiNextGraphemeBoundary(text, offset);
		EXPECT_EQ(offset, text.Len());	// z
		offset = UiNextGraphemeBoundary(text, offset);
		EXPECT_EQ(offset, text.Len());	// 末尾で止まる

		// 逆方向は同じ境界を辿る。
		EXPECT_EQ(UiPrevGraphemeBoundary(text, text.Len()), 28u);
		EXPECT_EQ(UiPrevGraphemeBoundary(text, 28), 20u);
		EXPECT_EQ(UiPrevGraphemeBoundary(text, 20), 9u);
		EXPECT_EQ(UiPrevGraphemeBoundary(text, 9), 3u);
		EXPECT_EQ(UiPrevGraphemeBoundary(text, 3), 0u);
		EXPECT_EQ(UiPrevGraphemeBoundary(text, 0), 0u);
		// コードポイントの途中の位置は先頭へ揃える。
		EXPECT_EQ(UiPrevGraphemeBoundary(text, 5), 3u);
	}

	TEST(UiUnicodeTest, CrLfIsOneGrapheme)
	{
		const StringView text{ u8"a\r\nb" };
		EXPECT_EQ(UiNextGraphemeBoundary(text, 1), 3u);
		EXPECT_EQ(UiPrevGraphemeBoundary(text, 3), 1u);
	}

	TEST(UiUnicodeTest, LineBreakOpportunities)
	{
		// 単語の内側では折らない。空白の後は折れる。空白の前では折らない。
		EXPECT_FALSE(UiIsLineBreakOpportunity('a', 'b'));
		EXPECT_TRUE(UiIsLineBreakOpportunity(' ', 'b'));
		EXPECT_FALSE(UiIsLineBreakOpportunity('a', ' '));
		// CJK は文字間で折れる。
		EXPECT_TRUE(UiIsLineBreakOpportunity(0x3042, 0x3044));	// あ|い
		EXPECT_TRUE(UiIsLineBreakOpportunity('a', 0x6F22));		// a|漢
		EXPECT_TRUE(UiIsLineBreakOpportunity(0x6F22, 'a'));		// 漢|a
		// 禁則: 行頭に句読点・小書き、行末に開き括弧は置かない。
		EXPECT_FALSE(UiIsLineBreakOpportunity(0x3042, 0x3002));	// あ|。
		EXPECT_FALSE(UiIsLineBreakOpportunity(0x3042, 0x3063));	// あ|っ
		EXPECT_FALSE(UiIsLineBreakOpportunity(0x300C, 0x3042));	// 「|あ
		EXPECT_FALSE(UiIsLineBreakOpportunity(0x3042, 0x30FC));	// あ|ー
		// 行頭では折らない。
		EXPECT_FALSE(UiIsLineBreakOpportunity(0, 0x3042));
	}
}
