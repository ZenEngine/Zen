#include <functional>
#include <gtest/gtest.h>

#include <ZnCore/Containers/String.h>
#include <ZnCore/Containers/InlineString.h>
#include <ZnCore/Containers/StringView.h>

#include <unordered_map>
#include <string_view>
#include <utility>

namespace
{
	using zen::AnsiString;
	using zen::Utf8String;
	using zen::AnsiStringView;

	//================ TString ================

	TEST(StringTest, DefaultIsEmptyAndNullTerminated)
	{
		const AnsiString s{};
		EXPECT_TRUE(s.IsEmpty());
		EXPECT_EQ(s.Len(), 0u);
		EXPECT_EQ(s.c_str()[0], '\0');
		EXPECT_EQ(s, AnsiStringView{ "" });
	}

	TEST(StringTest, ConstructsFromLiteralAndCompares)
	{
		const AnsiString s{ "hello" };
		EXPECT_EQ(s.Len(), 5u);
		EXPECT_TRUE(s == "hello");
		EXPECT_FALSE(s == "world");
		EXPECT_EQ(s.c_str()[5], '\0');
	}

	TEST(StringTest, CopyIsIndependent)
	{
		AnsiString a{ "source" };
		AnsiString b{ a };
		b.PushBack('!');
		EXPECT_EQ(a, "source");
		EXPECT_EQ(b, "source!");
	}

	TEST(StringTest, MoveStealsAndEmptiesSource)
	{
		AnsiString a{ "movable" };
		AnsiString b{ std::move(a) };
		EXPECT_EQ(b, "movable");
		EXPECT_TRUE(a.IsEmpty());
		EXPECT_EQ(a.Capacity(), 0u);
	}

	TEST(StringTest, AppendGrowsAndKeepsContent)
	{
		AnsiString s{};
		for (int i = 0; i < 100; ++i)
		{
			s += 'x';
		}
		EXPECT_EQ(s.Len(), 100u);
		EXPECT_GE(s.Capacity(), 100u);
		EXPECT_TRUE(s.StartsWith("xxx"));

		s = AnsiString{ "ab" };
		s += "cd";
		s.Append(AnsiStringView{ "ef" });
		EXPECT_EQ(s, "abcdef");
	}

	TEST(StringTest, Concatenation)
	{
		const AnsiString a{ "foo" };
		const AnsiString result{ a + "/" + AnsiStringView{ "bar" } };
		EXPECT_EQ(result, "foo/bar");
		EXPECT_EQ(a, "foo"); // 左辺は変更されない(値渡し)
	}

	TEST(StringTest, SubstringsReturnOwningCopies)
	{
		const AnsiString s{ "abcdef" };
		EXPECT_EQ(s.Left(3), "abc");
		EXPECT_EQ(s.Right(2), "ef");
		EXPECT_EQ(s.Mid(2, 3), "cde");
		EXPECT_EQ(s.SubStr(1), "bcdef");
	}

	TEST(StringTest, SearchDelegatesToView)
	{
		const AnsiString s{ "abcabc" };
		EXPECT_TRUE(s.Contains("bca"));
		EXPECT_TRUE(s.StartsWith("abc"));
		EXPECT_TRUE(s.EndsWith("abc"));
		EXPECT_EQ(s.Find('c'), 2u);
		EXPECT_EQ(s.Find("bc", 2), 4u);
		EXPECT_EQ(s.RFind("abc"), 3u);
	}

	TEST(StringTest, ToLowerReturnsLowercaseCopy)
	{
		const AnsiString source{ "Stats.GPU_123" };
		const AnsiString lower{ source.ToLower() };

		EXPECT_EQ(lower, "stats.gpu_123");
		EXPECT_EQ(source, "Stats.GPU_123");
		EXPECT_TRUE(source.EqualsIgnoreCase("stats.gpu_123"));
		EXPECT_TRUE(source.StartsWithIgnoreCase("stats"));
	}

	TEST(StringTest, OrderingAndViewComparison)
	{
		const AnsiString a{ "abc" };
		const AnsiString b{ "abd" };
		EXPECT_LT(a, b);
		EXPECT_GT(b, a);
		EXPECT_TRUE(a < AnsiStringView{ "abd" });
		EXPECT_TRUE(AnsiStringView{ "abc" } == a); // C++20 逆順合成
	}

	TEST(StringTest, ReserveDoesNotChangeContent)
	{
		AnsiString s{ "data" };
		s.Reserve(256);
		EXPECT_GE(s.Capacity(), 256u);
		EXPECT_EQ(s, "data");
		EXPECT_EQ(s.Len(), 4u);
	}

	TEST(StringTest, UsableAsHashKey)
	{
		std::unordered_map<AnsiString, int> map;
		map[AnsiString{ "alpha" }] = 1;
		map[AnsiString{ "beta" }] = 2;
		EXPECT_EQ(map.at(AnsiString{ "alpha" }), 1);
		EXPECT_EQ(map.at(AnsiString{ "beta" }), 2);
		// ハッシュは対応ビューと一致する。
		EXPECT_EQ(
			std::hash<AnsiString>{}(AnsiString{ "alpha" }),
			std::hash<AnsiStringView>{}(AnsiStringView{ "alpha" }));
	}

	TEST(StringTest, RangeForIteratesCharacters)
	{
		const AnsiString s{ "abc" };
		AnsiString collected{};
		for (const char ch : s)
		{
			collected.PushBack(ch);
		}
		EXPECT_EQ(collected, "abc");
	}

	TEST(StringTest, ResizeAndEmptyOperationsPreserveTermination)
	{
		AnsiString value{ "ab" };
		value.resize(5, 'x');
		EXPECT_EQ(value, "abxxx");
		EXPECT_EQ(value.c_str()[5], '\0');

		value.resize(1);
		EXPECT_EQ(value, "a");
		EXPECT_EQ(value.c_str()[1], '\0');

		value.Append("", 0);
		value.assign("", 0);
		EXPECT_TRUE(value.IsEmpty());
		EXPECT_EQ(value.c_str()[0], '\0');
	}

	TEST(StringTest, ConvertsToStandardStringViewWithoutCopy)
	{
		const AnsiString value{ "bridge" };
		const std::string_view view{ value };

		EXPECT_EQ(view, "bridge");
		EXPECT_EQ(view.data(), value.data());
	}

	TEST(StringTest, Utf8HoldsMultibyteBytesVerbatim)
	{
		// "日本語" のUTF-8(9バイト)。
		const Utf8String s{ u8"日本語" };
		EXPECT_EQ(s.Len(), 9u);
		EXPECT_TRUE(s == u8"日本語");
	}

	//================ TInlineString (SmallString) ================

	TEST(InlineStringTest, StaysInlineBelowCapacity)
	{
		zen::TInlineString<char, 16> s{ "short" };
		EXPECT_EQ(s, "short");
		EXPECT_FALSE(s.IsAllocated());
		EXPECT_EQ(s.Capacity(), 16u);
	}

	TEST(InlineStringTest, SpillsToHeapWhenExceedingCapacity)
	{
		zen::TInlineString<char, 8> s{ "12345678" };
		EXPECT_FALSE(s.IsAllocated()); // ちょうど8文字はインライン
		s += "9";
		EXPECT_TRUE(s.IsAllocated());
		EXPECT_EQ(s, "123456789");
		EXPECT_GE(s.Capacity(), 9u);
	}

	TEST(InlineStringTest, MoveFromHeapStealsAndFromInlineCopies)
	{
		// ヒープに溢れた相手からのmoveはポインタを盗む。
		zen::TInlineString<char, 4> heap{ "longerthaninline" };
		ASSERT_TRUE(heap.IsAllocated());
		zen::TInlineString<char, 4> movedHeap{ std::move(heap) };
		EXPECT_EQ(movedHeap, "longerthaninline");
		EXPECT_TRUE(heap.IsEmpty());

		// インラインの相手からのmoveはコピー。
		zen::TInlineString<char, 16> small{ "tiny" };
		ASSERT_FALSE(small.IsAllocated());
		zen::TInlineString<char, 16> movedSmall{ std::move(small) };
		EXPECT_EQ(movedSmall, "tiny");
	}

	TEST(InlineStringTest, ToStringProducesOwningString)
	{
		zen::TInlineString<char, 8> s{ "bridge" };
		const AnsiString owned{ s.ToString() };
		EXPECT_EQ(owned, "bridge");
		EXPECT_EQ(owned, s.ToView());
	}

	TEST(InlineStringTest, BuildAcrossBoundary)
	{
		zen::TInlineString<char8_t, 4> path{};
		path += u8"Saved";
		path += u8"/";
		path += u8"Zen.log";
		EXPECT_TRUE(path.IsAllocated());
		EXPECT_TRUE(path == u8"Saved/Zen.log");
	}

	TEST(InlineStringTest, EmptyAppendIsANoOp)
	{
		zen::TInlineString<char, 8> value{ "data" };
		value.Append("", 0);
		EXPECT_EQ(value, "data");
		EXPECT_FALSE(value.IsAllocated());
	}
}
