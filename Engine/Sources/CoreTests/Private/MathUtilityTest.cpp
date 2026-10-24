#include "MathTestHelpers.h"

#include <ZnCore/Math/MathUtility.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <utility>

namespace
{
	using zen::tests::TightTolerance;

	TEST(MathUtilityTest, ConstantsAndAngleConversionsAreConsistent)
	{
		EXPECT_NEAR(zen::Math::Pi, 3.14159265358979323846f, TightTolerance);
		EXPECT_FLOAT_EQ(zen::Math::RadiansToDegrees(zen::Math::Pi), 180.0f);
		EXPECT_FLOAT_EQ(zen::Math::DegreesToRadians(180.0f), zen::Math::Pi);
		EXPECT_NEAR(
			zen::Math::DegreesToRadians(zen::Math::RadiansToDegrees(1.2345f)),
			1.2345f,
			TightTolerance);
	}

	TEST(MathUtilityTest, ElementaryFunctionsMatchKnownValues)
	{
		EXPECT_FLOAT_EQ(zen::Math::Abs(-3.5f), 3.5f);
		EXPECT_FLOAT_EQ(zen::Math::Fabs(-3.5f), 3.5f);
		EXPECT_NEAR(zen::Math::Sin(zen::Math::Pi * 0.5f), 1.0f, TightTolerance);
		EXPECT_NEAR(zen::Math::Cos(zen::Math::Pi), -1.0f, TightTolerance);
		EXPECT_NEAR(zen::Math::Tan(zen::Math::Pi * 0.25f), 1.0f, TightTolerance);
		EXPECT_NEAR(zen::Math::Asin(0.5f), zen::Math::Pi / 6.0f, TightTolerance);
		EXPECT_NEAR(zen::Math::Acos(0.5f), zen::Math::Pi / 3.0f, TightTolerance);
		EXPECT_NEAR(zen::Math::Atan2(1.0f, -1.0f), zen::Math::Pi * 0.75f, TightTolerance);
		EXPECT_NEAR(zen::Math::Sinh(0.5f), std::sinh(0.5f), TightTolerance);
		EXPECT_NEAR(zen::Math::Cosh(0.5f), std::cosh(0.5f), TightTolerance);
		EXPECT_NEAR(zen::Math::Tanh(0.5f), std::tanh(0.5f), TightTolerance);

		const auto sinCos = zen::Math::SinCos(0.731f);
		EXPECT_FLOAT_EQ(sinCos.sin, zen::Math::Sin(0.731f));
		EXPECT_FLOAT_EQ(sinCos.cos, zen::Math::Cos(0.731f));
		EXPECT_NEAR(sinCos.sin * sinCos.sin + sinCos.cos * sinCos.cos, 1.0f, TightTolerance);
	}

	TEST(MathUtilityTest, ExponentialRoundingAndPowerFunctionsHandleRepresentativeInputs)
	{
		EXPECT_NEAR(zen::Math::Exp(1.0f), std::numbers::e_v<float>, TightTolerance);
		EXPECT_NEAR(zen::Math::Log(std::numbers::e_v<float>), 1.0f, TightTolerance);
		EXPECT_FLOAT_EQ(zen::Math::Log2(8.0f), 3.0f);
		EXPECT_FLOAT_EQ(zen::Math::Log10(1000.0f), 3.0f);
		EXPECT_FLOAT_EQ(zen::Math::Sqrt(81.0f), 9.0f);
		EXPECT_FLOAT_EQ(zen::Math::Pow(3.0f, 4.0f), 81.0f);
		EXPECT_FLOAT_EQ(zen::Math::Ceil(-1.2f), -1.0f);
		EXPECT_FLOAT_EQ(zen::Math::Floor(-1.2f), -2.0f);
		EXPECT_FLOAT_EQ(zen::Math::Round(1.5f), 2.0f);
		EXPECT_FLOAT_EQ(zen::Math::Round(-1.5f), -2.0f);
	}

	TEST(MathUtilityTest, SignNearZeroAndFloorLog2CoverBoundaries)
	{
		EXPECT_FLOAT_EQ(zen::Math::Sign(-100.0f), -1.0f);
		EXPECT_FLOAT_EQ(zen::Math::Sign(0.0f), 0.0f);
		EXPECT_FLOAT_EQ(zen::Math::Sign(-0.0f), 0.0f);
		EXPECT_FLOAT_EQ(zen::Math::Sign(100.0f), 1.0f);

		EXPECT_TRUE(zen::Math::IsNearlyZero(zen::Math::KindaSmallNumber));
		EXPECT_TRUE(zen::Math::IsNearlyZero(-zen::Math::KindaSmallNumber));
		EXPECT_FALSE(zen::Math::IsNearlyZero(std::nextafter(zen::Math::KindaSmallNumber, 1.0f)));
		EXPECT_TRUE(zen::Math::IsNearlyZero(0.25f, 0.25f));

		const std::array<std::pair<uint32_t, uint32_t>, 12> cases{ {
			{ 0u, 0u }, { 1u, 0u }, { 2u, 1u }, { 3u, 1u },
			{ 4u, 2u }, { 7u, 2u }, { 8u, 3u }, { 15u, 3u },
			{ 16u, 4u }, { 31u, 4u }, { 0x80000000u, 31u }, { 0xffffffffu, 31u }
		} };
		for (const auto& [input, expected] : cases)
		{
			EXPECT_EQ(zen::Math::FloorLog2(input), expected) << "input=" << input;
		}
	}
}
