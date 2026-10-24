#include <gtest/gtest.h>

#include <ZnCore/Containers/StringView.h>

namespace
{
	using zen::AnsiStringView;

	TEST(StringViewTest, EmptyValuesCompareAndMatchSafely)
	{
		const AnsiStringView empty{};
		const AnsiStringView value{ "abc" };

		EXPECT_TRUE(empty.Equals({}));
		EXPECT_FALSE(empty.Equals(value));
		EXPECT_TRUE(value.StartsWith(""));
		EXPECT_TRUE(value.EndsWith(""));
		EXPECT_FALSE(empty.StartsWith('a'));
		EXPECT_FALSE(empty.EndsWith('a'));
		EXPECT_EQ(value.Compare("abcd"), -1);
		EXPECT_EQ(AnsiStringView{ "abcd" }.Compare(value), 1);
	}

	TEST(StringViewTest, FindHandlesEmptyLongAndBoundaryNeedles)
	{
		const AnsiStringView value{ "abcabc" };

		EXPECT_EQ(value.Find("", 3), 3u);
		EXPECT_EQ(value.Find("", 7), AnsiStringView::npos);
		EXPECT_EQ(value.Find("abcabcx"), AnsiStringView::npos);
		EXPECT_EQ(value.Find("abc", 1), 3u);
		EXPECT_EQ(value.Find("cab"), 2u);
		EXPECT_EQ(value.Find('c', 3), 5u);
		EXPECT_EQ(value.Find('x'), AnsiStringView::npos);

		EXPECT_EQ(value.RFind(""), value.Len());
		EXPECT_EQ(value.RFind("abcabcx"), AnsiStringView::npos);
		EXPECT_EQ(value.RFind("abc"), 3u);
		EXPECT_EQ(value.RFind("x"), AnsiStringView::npos);
	}

	TEST(StringViewTest, FindLastOfClampsStartAndHandlesEmptySets)
	{
		const AnsiStringView value{ "path/to/file.txt" };

		EXPECT_EQ(value.FindLastOf("/\\"), 7u);
		EXPECT_EQ(value.FindLastOf('.', 100), 12u);
		EXPECT_EQ(value.FindLastOf(""), AnsiStringView::npos);
		EXPECT_EQ(AnsiStringView{}.FindLastOf('/'), AnsiStringView::npos);
		EXPECT_EQ(value.FindLastOf('t'), 15u);
		EXPECT_EQ(value.FindLastOf('z'), AnsiStringView::npos);
	}

	TEST(StringViewTest, IgnoreCaseHelpersUseAsciiFolding)
	{
		const AnsiStringView value{ "Stats.GPU" };

		EXPECT_TRUE(value.EqualsIgnoreCase("stats.gpu"));
		EXPECT_TRUE(value.StartsWithIgnoreCase("STATS"));
		EXPECT_FALSE(value.EqualsIgnoreCase("stats.cpu"));
		EXPECT_FALSE(value.StartsWithIgnoreCase("statx"));
		EXPECT_FALSE(value.StartsWithIgnoreCase("stats.gpu.extra"));

		const zen::Utf8StringView utf8{ u8"Åbc" };
		EXPECT_FALSE(utf8.EqualsIgnoreCase(u8"åbc"));
	}
}
