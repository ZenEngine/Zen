#include <gtest/gtest.h>

#include <ZnCore/Math/Vector2i.h>

namespace
{
	TEST(Vector2iTest, ConstructionAccessMutationAndConstantsPreserveComponents)
	{
		zen::Vector2i value;
		EXPECT_EQ(value, zen::Vector2i::Zero);
		EXPECT_EQ(zen::Vector2i(7), zen::Vector2i(7, 7));
		EXPECT_EQ(zen::Vector2i::One, zen::Vector2i(1, 1));

		value.SetX(-12);
		value.SetY(34);
		EXPECT_EQ(value.GetX(), -12);
		EXPECT_EQ(value.GetY(), 34);
		EXPECT_EQ(value[0], -12);
		EXPECT_EQ(value[1], 34);
		value[0] = 9;
		value[1] = -8;
		EXPECT_EQ(value, zen::Vector2i(9, -8));

		const zen::Vector2i constant{ 5, 6 };
		EXPECT_EQ(constant[0], 5);
		EXPECT_EQ(constant[1], 6);
	}

	TEST(Vector2iTest, ArithmeticOperatorsAreComponentWiseAndCompoundOperatorsReturnSelf)
	{
		const zen::Vector2i a{ 8, -15 };
		const zen::Vector2i b{ -2, 3 };
		EXPECT_EQ(-a, zen::Vector2i(-8, 15));
		EXPECT_EQ(a + b, zen::Vector2i(6, -12));
		EXPECT_EQ(a - b, zen::Vector2i(10, -18));
		EXPECT_EQ(a * b, zen::Vector2i(-16, -45));
		EXPECT_EQ(a * -3, zen::Vector2i(-24, 45));
		EXPECT_EQ(-3 * a, zen::Vector2i(-24, 45));
		EXPECT_EQ(a / b, zen::Vector2i(-4, -5));
		EXPECT_NE(a, b);
		EXPECT_FALSE(a != a);

		zen::Vector2i value = a;
		EXPECT_EQ(&(value += b), &value);
		EXPECT_EQ(value, zen::Vector2i(6, -12));
		EXPECT_EQ(&(value -= b), &value);
		EXPECT_EQ(&(value *= b), &value);
		EXPECT_EQ(value, zen::Vector2i(-16, -45));
		EXPECT_EQ(&(value /= b), &value);
		EXPECT_EQ(value, a);
	}
}
