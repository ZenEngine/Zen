#include <ZnCore/Strings/String.h>
#include <gtest/gtest.h>

#include <ZnCore/Misc/Guid.h>

namespace
{
	using zen::Guid;

	TEST(GuidTest, DefaultIsInvalid)
	{
		const Guid g{};
		EXPECT_FALSE(g.IsValid());
		EXPECT_EQ(g.low, 0u);
		EXPECT_EQ(g.high, 0u);
	}

	TEST(GuidTest, GenerateIsValidAndUnique)
	{
		const Guid a{ Guid::Generate() };
		const Guid b{ Guid::Generate() };
		EXPECT_TRUE(a.IsValid());
		EXPECT_TRUE(b.IsValid());
		EXPECT_NE(a, b); // 衝突はまず無い
	}

	TEST(GuidTest, Equality)
	{
		const Guid a{ Guid::Generate() };
		Guid copy{ a };
		EXPECT_EQ(a, copy);
		copy.low ^= 1u;
		EXPECT_NE(a, copy);
	}

	TEST(GuidTest, ToStringFormat)
	{
		const Guid g{ Guid::Generate() };
		const zen::String s{ g.ToString() };
		// "xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx" = 36文字、ハイフン位置は 8,13,18,23。
		ASSERT_EQ(s.Len(), 36u);
		EXPECT_EQ(s[8], u8'-');
		EXPECT_EQ(s[13], u8'-');
		EXPECT_EQ(s[18], u8'-');
		EXPECT_EQ(s[23], u8'-');
	}
}
