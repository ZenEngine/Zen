#include <gtest/gtest.h>

#include <ZnCore/Duration.h>

namespace
{
	using zen::Duration;

	TEST(DurationTest, ComponentsAndConversion)
	{
		const Duration d{ 2, 500'000'000 };
		EXPECT_EQ(d.AsSecs(), 2u);
		EXPECT_EQ(d.AsSubsecsNanos(), 500'000'000u);
		EXPECT_EQ(d.AsNanoSeconds(), 2'500'000'000ull);
	}

	TEST(DurationTest, FromSecondsSplitsIntoSecsAndNanos)
	{
		const Duration d{ Duration::FromSeconds(1.25) };
		EXPECT_EQ(d.AsSecs(), 1u);
		EXPECT_EQ(d.AsSubsecsNanos(), 250'000'000u);
	}

	TEST(DurationTest, FromNanoSecondsRoundTrips)
	{
		const Duration d{ Duration::FromNanoSeconds(3'750'000'000ull) };
		EXPECT_EQ(d.AsSecs(), 3u);
		EXPECT_EQ(d.AsSubsecsNanos(), 750'000'000u);
	}

	TEST(DurationTest, CheckedSubSimple)
	{
		const Duration a{ 5, 800'000'000 };
		const Duration b{ 2, 300'000'000 };
		const auto result{ a.CheckedSub(b) };
		ASSERT_TRUE(result.has_value());
		EXPECT_EQ(result->AsSecs(), 3u);
		EXPECT_EQ(result->AsSubsecsNanos(), 500'000'000u);
	}

	// ナノ秒の引き算で秒から繰り下げが必要なケース(境界・間違えやすい)。
	TEST(DurationTest, CheckedSubBorrowsFromSeconds)
	{
		const Duration a{ 5, 200'000'000 };
		const Duration b{ 2, 800'000'000 };
		const auto result{ a.CheckedSub(b) };
		ASSERT_TRUE(result.has_value());
		// 5.2 - 2.8 = 2.4
		EXPECT_EQ(result->AsSecs(), 2u);
		EXPECT_EQ(result->AsSubsecsNanos(), 400'000'000u);
	}

	TEST(DurationTest, CheckedSubUnderflowReturnsNullopt)
	{
		// 秒が足りない
		EXPECT_FALSE(Duration(2, 0).CheckedSub(Duration(3, 0)).has_value());
		// 秒は同じだがナノで繰り下げできない(0秒から借りられない)
		EXPECT_FALSE(Duration(0, 100).CheckedSub(Duration(0, 200)).has_value());
	}

	TEST(DurationTest, SaturatingSubClampsToZero)
	{
		const Duration result{ Duration(1, 0).SaturatingSub(Duration(5, 0)) };
		EXPECT_EQ(result.AsNanoSeconds(), 0ull);
	}

	TEST(DurationTest, Ordering)
	{
		EXPECT_TRUE(Duration(1, 0) < Duration(1, 1));
		EXPECT_TRUE(Duration(1, 999'999'999) < Duration(2, 0));
		EXPECT_TRUE(Duration(2, 0) == Duration(2, 0));
		EXPECT_TRUE(Duration(3, 0) > Duration(2, 999'999'999));
	}
}
