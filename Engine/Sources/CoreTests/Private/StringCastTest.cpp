#include <gtest/gtest.h>

#include <ZnCore/Strings/StringCast.h>
#include <string>
#include <string_view>

TEST(StringCastTest, Utf8AndWideRoundTrip)
{
	const std::string utf8{ "Zen \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E" };
	const auto wide{ zen::StrCast<wchar_t>(utf8) };
	ASSERT_TRUE(wide.IsValid());
	EXPECT_EQ(wide.View(), L"Zen \u65E5\u672C\u8A9E");
	EXPECT_STREQ(*wide, L"Zen \u65E5\u672C\u8A9E");

	const auto roundTrip{ zen::StrCast<char>(wide.View()) };
	ASSERT_TRUE(roundTrip.IsValid());
	EXPECT_EQ(roundTrip.View(), utf8);
}

TEST(StringCastTest, Char8BridgePreservesUtf8Bytes)
{
	const std::string utf8{ "Saved/\xE7\x94\xBB\xE5\x83\x8F.png" };
	const auto char8{ zen::StrCast<char8_t>(utf8) };
	ASSERT_TRUE(char8.IsValid());
	EXPECT_EQ(char8.Length(), utf8.size());

	const auto narrow{ zen::StrCast<char>(char8.View()) };
	EXPECT_TRUE(narrow.IsValid());
	EXPECT_EQ(narrow.View(), utf8);
}

TEST(StringCastTest, InvalidUtf8IsReported)
{
	const char invalidBytes[]{ static_cast<char>(0xC3), static_cast<char>(0x28) };
	const auto wide{ zen::StrCast<wchar_t>(std::string_view{ invalidBytes, sizeof(invalidBytes) }) };
	EXPECT_FALSE(wide.IsValid());
	EXPECT_TRUE(wide.View().empty());
}

TEST(StringCastTest, ConvertsSupplementaryCodePoint)
{
	const std::string emoji{
		static_cast<char>(0xF0),
		static_cast<char>(0x9F),
		static_cast<char>(0x98),
		static_cast<char>(0x80)
	};

	const auto wide{ zen::StrCast<wchar_t>(std::string_view{ emoji }) };
	ASSERT_TRUE(wide.IsValid());
	EXPECT_EQ(wide.Length(), sizeof(wchar_t) == 2 ? 2u : 1u);

	const auto roundTrip{ zen::StrCast<char>(wide.View()) };
	ASSERT_TRUE(roundTrip.IsValid());
	EXPECT_EQ(roundTrip.View(), emoji);
}

TEST(StringCastTest, ConvertsTwoByteUtf8CodePoint)
{
	const std::string copyright{
		static_cast<char>(0xC2),
		static_cast<char>(0xA9)
	};
	const auto wide{ zen::StrCast<wchar_t>(std::string_view{ copyright }) };
	ASSERT_TRUE(wide.IsValid());

	const auto roundTrip{ zen::StrCast<char>(wide.View()) };
	ASSERT_TRUE(roundTrip.IsValid());
	EXPECT_EQ(roundTrip.View(), copyright);
}

TEST(StringCastTest, RejectsMalformedUtf8Sequences)
{
	const std::string overlong{ static_cast<char>(0xC0), static_cast<char>(0xAF) };
	const std::string surrogate{
		static_cast<char>(0xED),
		static_cast<char>(0xA0),
		static_cast<char>(0x80)
	};
	const std::string outOfRange{
		static_cast<char>(0xF4),
		static_cast<char>(0x90),
		static_cast<char>(0x80),
		static_cast<char>(0x80)
	};
	const std::string truncated{ static_cast<char>(0xE3), static_cast<char>(0x81) };

	EXPECT_FALSE(zen::StrCast<wchar_t>(std::string_view{ overlong }).IsValid());
	EXPECT_FALSE(zen::StrCast<wchar_t>(std::string_view{ surrogate }).IsValid());
	EXPECT_FALSE(zen::StrCast<wchar_t>(std::string_view{ outOfRange }).IsValid());
	EXPECT_FALSE(zen::StrCast<wchar_t>(std::string_view{ truncated }).IsValid());
}

TEST(StringCastTest, RejectsMalformedWideSequences)
{
	std::wstring invalid;
	if constexpr (sizeof(wchar_t) == 2)
	{
		invalid.push_back(static_cast<wchar_t>(0xD800u));
	}
	else
	{
		invalid.push_back(static_cast<wchar_t>(0x110000u));
	}

	const auto utf8{ zen::StrCast<char>(std::wstring_view{ invalid }) };
	EXPECT_FALSE(utf8.IsValid());
	EXPECT_TRUE(utf8.View().empty());
}

TEST(StringCastTest, RejectsBrokenUtf16SurrogatePairs)
{
	if constexpr (sizeof(wchar_t) == 2)
	{
		const std::wstring highFollowedByText{
			static_cast<wchar_t>(0xD800u),
			L'A'
		};
		const std::wstring standaloneLow{
			static_cast<wchar_t>(0xDC00u)
		};
		EXPECT_FALSE(zen::StrCast<char>(std::wstring_view{ highFollowedByText }).IsValid());
		EXPECT_FALSE(zen::StrCast<char>(std::wstring_view{ standaloneLow }).IsValid());
	}
}

TEST(StringCastTest, PreservesEmbeddedNull)
{
	const std::string source{ 'A', '\0', 'B' };
	const auto wide{ zen::StrCast<wchar_t>(std::string_view{ source.data(), source.size() }) };
	ASSERT_TRUE(wide.IsValid());
	ASSERT_EQ(wide.Length(), 3u);

	const auto roundTrip{ zen::StrCast<char>(wide.View()) };
	ASSERT_TRUE(roundTrip.IsValid());
	EXPECT_EQ(roundTrip.View(), std::string_view(source.data(), source.size()));
}
