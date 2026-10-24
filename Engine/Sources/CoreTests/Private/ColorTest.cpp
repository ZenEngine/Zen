#include "MathTestHelpers.h"
#include <ZnCore/CoreTypes.h>

#include <ZnCore/Math/Color.h>

namespace
{
	using zen::tests::TightTolerance;

	TEST(ColorTest, ConstructionMutationAndEqualityCheckEveryChannel)
	{
		zen::Color value{ 1, 2, 3 };
		EXPECT_EQ(value, zen::Color(1, 2, 3, 255));
		EXPECT_EQ(value.GetR(), 1);
		EXPECT_EQ(value.GetG(), 2);
		EXPECT_EQ(value.GetB(), 3);
		EXPECT_EQ(value.GetA(), 255);

		value.SetR(10);
		value.SetG(20);
		value.SetB(30);
		value.SetA(40);
		EXPECT_EQ(value, zen::Color(10, 20, 30, 40));
		EXPECT_NE(value, zen::Color(11, 20, 30, 40));
		EXPECT_NE(value, zen::Color(10, 21, 30, 40));
		EXPECT_NE(value, zen::Color(10, 20, 31, 40));
		EXPECT_NE(value, zen::Color(10, 20, 30, 41));
		EXPECT_FALSE(value != value);
	}

	TEST(LinearColorTest, ConstructionMutationEqualityAndSrgbConversionAreCorrect)
	{
		const zen::LinearColor zero{ zen::forceinit };
		EXPECT_EQ(zero, zen::LinearColor(0.0f, 0.0f, 0.0f, 0.0f));

		zen::LinearColor value{ 0.1f, 0.2f, 0.3f };
		EXPECT_FLOAT_EQ(value.GetR(), 0.1f);
		EXPECT_FLOAT_EQ(value.GetG(), 0.2f);
		EXPECT_FLOAT_EQ(value.GetB(), 0.3f);
		EXPECT_FLOAT_EQ(value.GetA(), 1.0f);
		value.SetR(0.4f);
		value.SetG(0.5f);
		value.SetB(0.6f);
		value.SetA(0.7f);
		EXPECT_EQ(value, zen::LinearColor(0.4f, 0.5f, 0.6f, 0.7f));
		EXPECT_NE(value, zen::LinearColor(0.4f, 0.5f, 0.6f, 0.8f));
		EXPECT_FALSE(value != value);

		const auto black = zen::LinearColor::FromSrgb(zen::Color(0, 0, 0, 0));
		EXPECT_EQ(black, zen::LinearColor(0.0f, 0.0f, 0.0f, 0.0f));
		const auto white = zen::LinearColor::FromSrgb(zen::Color(255, 255, 255, 255));
		EXPECT_EQ(white, zen::LinearColor(1.0f, 1.0f, 1.0f, 1.0f));
		const auto converted = zen::LinearColor::FromSrgb(zen::Color(1, 128, 254, 64));
		EXPECT_NEAR(converted.GetR(), 0.00030352698f, TightTolerance);
		EXPECT_NEAR(converted.GetG(), 0.2158605f, TightTolerance);
		EXPECT_NEAR(converted.GetB(), 0.9911021f, TightTolerance);
		EXPECT_NEAR(converted.GetA(), 64.0f / 255.0f, TightTolerance);
	}
}
