#include <gtest/gtest.h>

#include <ZnCore/DateTime.h>

namespace
{
	using zen::DateTime;

	// 壁時計は非決定的なので、フィールドが妥当な範囲に収まることだけ検証する。
	void ExpectValidCalendar(const DateTime& dt)
	{
		EXPECT_GE(dt.year, 2020);
		EXPECT_LE(dt.year, 2200);
		EXPECT_GE(dt.month, 1);
		EXPECT_LE(dt.month, 12);
		EXPECT_GE(dt.day, 1);
		EXPECT_LE(dt.day, 31);
		EXPECT_LE(dt.hour, 23);
		EXPECT_LE(dt.minute, 59);
		EXPECT_LE(dt.second, 60); // うるう秒
		EXPECT_LE(dt.millisecond, 999);
	}

	TEST(DateTimeTest, NowIsWithinValidRanges)
	{
		ExpectValidCalendar(DateTime::Now());
	}

	TEST(DateTimeTest, UtcNowIsWithinValidRanges)
	{
		ExpectValidCalendar(DateTime::UtcNow());
	}

	TEST(DateTimeTest, EqualityAndDefault)
	{
		const DateTime a{ .year = 2026, .month = 6, .day = 15 };
		DateTime b{ a };
		EXPECT_EQ(a, b);
		b.day = 16;
		EXPECT_NE(a, b);
		EXPECT_TRUE(a < b); // operator<=> 既定(年→月→日…の辞書順)
	}
}
