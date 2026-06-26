#include <gtest/gtest.h>

#include <ZnCore/Math/Vector2.h>

namespace
{
	TEST(Vector2fTest, ConstructionAccessMutationAndConstantsPreserveComponents)
	{
		zen::Vector2f value;
		EXPECT_EQ(value, zen::Vector2f::Zero);
		EXPECT_EQ(zen::Vector2f(7.0f), zen::Vector2f(7.0f, 7.0f));
		EXPECT_EQ(zen::Vector2f::One, zen::Vector2f(1.0f, 1.0f));

		value.SetX(-12.0f);
		value.SetY(34.0f);
		EXPECT_FLOAT_EQ(value.GetX(), -12.0f);
		EXPECT_FLOAT_EQ(value.GetY(), 34.0f);
		EXPECT_FLOAT_EQ(value[0], -12.0f);
		EXPECT_FLOAT_EQ(value[1], 34.0f);
		value[0] = 9.0f;
		value[1] = -8.0f;
		EXPECT_EQ(value, zen::Vector2f(9.0f, -8.0f));

		const zen::Vector2f constant{ 5.0f, 6.0f };
		EXPECT_FLOAT_EQ(constant[0], 5.0f);
		EXPECT_FLOAT_EQ(constant[1], 6.0f);
	}

	TEST(Vector2fTest, ArithmeticOperatorsAreComponentWiseAndCompoundOperatorsReturnSelf)
	{
		const zen::Vector2f a{ 8.0f, -15.0f };
		const zen::Vector2f b{ -2.0f, 3.0f };
		EXPECT_EQ(-a, zen::Vector2f(-8.0f, 15.0f));
		EXPECT_EQ(a + b, zen::Vector2f(6.0f, -12.0f));
		EXPECT_EQ(a - b, zen::Vector2f(10.0f, -18.0f));
		EXPECT_EQ(a * b, zen::Vector2f(-16.0f, -45.0f));
		EXPECT_EQ(a * -3.0f, zen::Vector2f(-24.0f, 45.0f));
		EXPECT_EQ(-3.0f * a, zen::Vector2f(-24.0f, 45.0f));
		EXPECT_EQ(a / b, zen::Vector2f(-4.0f, -5.0f));
		EXPECT_EQ(a / 2.0f, zen::Vector2f(4.0f, -7.5f));
		EXPECT_NE(a, b);
		EXPECT_FALSE(a != a);

		zen::Vector2f value = a;
		EXPECT_EQ(&(value += b), &value);
		EXPECT_EQ(value, zen::Vector2f(6.0f, -12.0f));
		EXPECT_EQ(&(value -= b), &value);
		EXPECT_EQ(&(value *= b), &value);
		EXPECT_EQ(value, zen::Vector2f(-16.0f, -45.0f));
		EXPECT_EQ(&(value /= b), &value);
		EXPECT_EQ(value, a);
	}
}
