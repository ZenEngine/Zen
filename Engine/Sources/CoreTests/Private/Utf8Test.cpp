#include <gtest/gtest.h>

#include <ZnCore/Math/RandomStream.h>
#include <ZnCore/Strings/StringCast.h>
#include <ZnCore/Strings/Utf8.h>
#include <string>
#include <string_view>

namespace
{
	std::u8string_view View(const std::string& bytes)
	{
		return std::u8string_view{ reinterpret_cast<const char8_t*>(bytes.data()), bytes.size() };
	}
}

TEST(Utf8Test, AcceptsWellFormedText)
{
	EXPECT_TRUE(zen::IsValidUtf8(std::u8string_view{}));
	EXPECT_TRUE(zen::IsValidUtf8(u8"Zen"));
	EXPECT_TRUE(zen::IsValidUtf8(u8"日本語のテキストと ASCII が混ざった長めの文字列"));
	EXPECT_TRUE(zen::IsValidUtf8(View("\xF0\x9F\x98\x80")));      // U+1F600(4 バイト)
	EXPECT_TRUE(zen::IsValidUtf8(View("\xF4\x8F\xBF\xBF")));      // U+10FFFF(上限)
	EXPECT_TRUE(zen::IsValidUtf8(View("\xED\x9F\xBF")));          // U+D7FF(サロゲートの直前)
}

TEST(Utf8Test, RejectsMalformedSequences)
{
	EXPECT_FALSE(zen::IsValidUtf8(View("\xC0\xAF")));             // overlong '/'
	EXPECT_FALSE(zen::IsValidUtf8(View("\xE0\x80\xAF")));         // overlong(3 バイト)
	EXPECT_FALSE(zen::IsValidUtf8(View("\xF0\x80\x80\xAF")));     // overlong(4 バイト)
	EXPECT_FALSE(zen::IsValidUtf8(View("\xED\xA0\x80")));         // U+D800(サロゲート)
	EXPECT_FALSE(zen::IsValidUtf8(View("\xF4\x90\x80\x80")));     // U+110000(範囲外)
	EXPECT_FALSE(zen::IsValidUtf8(View("\x80")));                 // 先頭が継続バイト
	EXPECT_FALSE(zen::IsValidUtf8(View("\xE6\x97")));             // 途中で切れた並び
	EXPECT_FALSE(zen::IsValidUtf8(View("\xE6\x41\xA5")));         // 継続バイトでない
	EXPECT_FALSE(zen::IsValidUtf8(View("\xFF")));
}

TEST(Utf8Test, FindsABadByteAtEveryPositionAroundTheAsciiSkip)
{
	// ASCII を 8 バイトずつ飛ばす経路の境界(語の内側・語の境目・末尾の端数・マルチバイト文字の直後)で取りこぼさないこと。
	for (uint32_t length{ 1 }; length <= 40; ++length)
	{
		for (uint32_t bad{ 0 }; bad < length; ++bad)
		{
			std::string ascii(length, 'a');
			ascii[bad] = '\x80';
			EXPECT_FALSE(zen::IsValidUtf8(View(ascii))) << "length " << length << " bad " << bad;

			std::string afterMultiByte{ "\xE6\x97\xA5" };
			afterMultiByte += std::string(length, 'b');
			afterMultiByte[3 + bad] = '\xFF';
			EXPECT_FALSE(zen::IsValidUtf8(View(afterMultiByte))) << "length " << length << " bad " << bad;
		}
		EXPECT_TRUE(zen::IsValidUtf8(View(std::string(length, 'a'))));
	}
}

TEST(Utf8Test, AgreesWithTheStringCastDecoderOnRandomBytes)
{
	// 独立した実装(StringCast の UTF-8 → UTF-16 変換)を基準にする。ASCII が多い列と全バイト一様の列の両方。
	zen::RandomStream random{ 0x5EEDu };
	for (uint32_t trial{ 0 }; trial < 20000; ++trial)
	{
		const uint32_t length{ random.NextU32(48) };
		const bool mostlyAscii{ (trial & 1u) != 0 };
		std::string bytes(length, '\0');
		for (char& c : bytes)
		{
			const uint32_t roll{ random.NextU32(100) };
			c = static_cast<char>(mostlyAscii && roll < 90 ? 0x20u + random.NextU32(0x5Fu) : random.NextU32(256));
		}
		const bool expected{ zen::StrCast<wchar_t>(View(bytes)).IsValid() };
		EXPECT_EQ(zen::IsValidUtf8(View(bytes)), expected) << "trial " << trial;
	}
}
