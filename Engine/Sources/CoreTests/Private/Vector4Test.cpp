#include <gtest/gtest.h>

#include <ZnCore/Math/Vector4.h>

namespace
{
	TEST(Vector4fTest, EqualityChecksEveryLane)
	{
		EXPECT_EQ(zen::Vector4f(2.0f), zen::Vector4f(2.0f, 2.0f, 2.0f, 2.0f));
		const zen::Vector4f base{ 1.0f, 2.0f, 3.0f, 4.0f };
		EXPECT_EQ(base, base);
		EXPECT_NE(base, zen::Vector4f(9.0f, 2.0f, 3.0f, 4.0f));
		EXPECT_NE(base, zen::Vector4f(1.0f, 9.0f, 3.0f, 4.0f));
		EXPECT_NE(base, zen::Vector4f(1.0f, 2.0f, 9.0f, 4.0f));
		EXPECT_NE(base, zen::Vector4f(1.0f, 2.0f, 3.0f, 9.0f));
		EXPECT_FALSE(base != base);
	}
}
