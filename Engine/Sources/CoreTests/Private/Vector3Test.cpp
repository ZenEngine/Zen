#include "MathTestHelpers.h"

#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Math/Vector3.h>

#include <DirectXMath.h>

#include <limits>

namespace
{
	using zen::tests::ExpectVector3Near;
	using zen::tests::TightTolerance;

	TEST(Vector3fTest, ConstructionAccessMutationAndConstantsPreserveComponents)
	{
		const zen::Vector3f zero{ zen::forceinit };
		EXPECT_EQ(zero, zen::Vector3f::Zero);
		EXPECT_EQ(zen::Vector3f(4.0f), zen::Vector3f(4.0f, 4.0f, 4.0f));
		EXPECT_EQ(zen::Vector3f::One, zen::Vector3f(1.0f, 1.0f, 1.0f));
		EXPECT_EQ(zen::Vector3f::Forward, zen::Vector3f(0.0f, 0.0f, -1.0f));
		EXPECT_EQ(zen::Vector3f::Backward, -zen::Vector3f::Forward);
		EXPECT_EQ(zen::Vector3f::Left, -zen::Vector3f::Right);
		EXPECT_EQ(zen::Vector3f::Down, -zen::Vector3f::Up);

		zen::Vector3f value{ 1.0f, 2.0f, 3.0f };
		value.SetX(-1.0f);
		value.SetY(-2.0f);
		value.SetZ(-3.0f);
		EXPECT_FLOAT_EQ(value.GetX(), -1.0f);
		EXPECT_FLOAT_EQ(value.GetY(), -2.0f);
		EXPECT_FLOAT_EQ(value.GetZ(), -3.0f);
		value[0] = 10.0f;
		value[1] = 20.0f;
		value[2] = 30.0f;
		EXPECT_EQ(value, zen::Vector3f(10.0f, 20.0f, 30.0f));

		const zen::Vector3f constant{ -4.0f, 5.0f, -6.0f };
		EXPECT_FLOAT_EQ(constant[0], -4.0f);
		EXPECT_FLOAT_EQ(constant[1], 5.0f);
		EXPECT_FLOAT_EQ(constant[2], -6.0f);
	}

	TEST(Vector3fTest, ArithmeticOperatorsAndCompoundOperatorsAreComponentWise)
	{
		const zen::Vector3f a{ 8.0f, -15.0f, 2.5f };
		const zen::Vector3f b{ -2.0f, 3.0f, 0.5f };
		EXPECT_EQ(-a, zen::Vector3f(-8.0f, 15.0f, -2.5f));
		EXPECT_EQ(a + b, zen::Vector3f(6.0f, -12.0f, 3.0f));
		EXPECT_EQ(a - b, zen::Vector3f(10.0f, -18.0f, 2.0f));
		EXPECT_EQ(a * b, zen::Vector3f(-16.0f, -45.0f, 1.25f));
		EXPECT_EQ(a * -2.0f, zen::Vector3f(-16.0f, 30.0f, -5.0f));
		EXPECT_EQ(-2.0f * a, zen::Vector3f(-16.0f, 30.0f, -5.0f));
		EXPECT_EQ(a / b, zen::Vector3f(-4.0f, -5.0f, 5.0f));
		EXPECT_EQ(a / 2.0f, zen::Vector3f(4.0f, -7.5f, 1.25f));
		EXPECT_NE(a, b);
		EXPECT_FALSE(a != a);

		zen::Vector3f value = a;
		EXPECT_EQ(&(value += b), &value);
		EXPECT_EQ(&(value -= b), &value);
		EXPECT_EQ(&(value *= b), &value);
		EXPECT_EQ(value, zen::Vector3f(-16.0f, -45.0f, 1.25f));
		EXPECT_EQ(&(value /= b), &value);
		EXPECT_EQ(value, a);
	}

	TEST(Vector3fTest, LengthDistanceNormalizationAndNearZeroHandleBoundaries)
	{
		const zen::Vector3f value{ 2.0f, -3.0f, 6.0f };
		EXPECT_FLOAT_EQ(value.LengthSquared(), 49.0f);
		EXPECT_FLOAT_EQ(value.Length(), 7.0f);
		ExpectVector3Near(value.NormalizedUnsafe(), zen::Vector3f(2.0f / 7.0f, -3.0f / 7.0f, 6.0f / 7.0f));
		EXPECT_NEAR(value.NormalizedUnsafe().Length(), 1.0f, TightTolerance);
		EXPECT_FLOAT_EQ(zen::Vector3f::DistanceSquared(value, zen::Vector3f::Zero), 49.0f);
		EXPECT_FLOAT_EQ(zen::Vector3f::Distance(value, zen::Vector3f::Zero), 7.0f);

		EXPECT_TRUE(zen::Vector3f(1.0e-5f, -1.0e-5f, 0.0f).IsNearlyZero());
		EXPECT_FALSE(zen::Vector3f(0.0f, 0.0f, 1.1e-4f).IsNearlyZero());
		EXPECT_TRUE(zen::Vector3f(0.2f, -0.2f, 0.0f).IsNearlyZero(0.2f));
	}

	TEST(Vector3fTest, NormalizedOrAndTryNormalizedFallBackOnZeroAndNonFinite)
	{
		const zen::Vector3f value{ 2.0f, -3.0f, 6.0f };
		const zen::Vector3f fallback{ 0.0f, 1.0f, 0.0f };
		ExpectVector3Near(value.NormalizedOr(fallback), value.NormalizedUnsafe());
		EXPECT_TRUE(value.NormalizedOr(fallback).IsNormalized());
		ASSERT_TRUE(value.TryNormalized().has_value());
		ExpectVector3Near(*value.TryNormalized(), value.NormalizedUnsafe());

		// ゼロ長は fallback(黙ってゼロにしない)。
		EXPECT_EQ(zen::Vector3f::Zero.NormalizedOr(fallback), fallback);
		EXPECT_FALSE(zen::Vector3f::Zero.TryNormalized().has_value());

		// NaN / inf も fallback。
		const float nan{ std::numeric_limits<float>::quiet_NaN() };
		const float inf{ std::numeric_limits<float>::infinity() };
		EXPECT_EQ(zen::Vector3f(nan, 0.0f, 0.0f).NormalizedOr(fallback), fallback);
		EXPECT_EQ(zen::Vector3f(inf, 0.0f, 0.0f).NormalizedOr(fallback), fallback);

		EXPECT_TRUE(zen::Vector3f(1.0f, 0.0f, 0.0f).IsNormalized());
		EXPECT_FALSE(zen::Vector3f(1.0f, 1.0f, 0.0f).IsNormalized());
		EXPECT_FALSE(zen::Vector3f::Zero.IsNormalized());
		EXPECT_TRUE(zen::Vector3f(1.01f, 0.0f, 0.0f).IsNormalized(0.05f));
	}

	TEST(Vector3fTest, VectorOperationsUseCorrectOrientationAndComponents)
	{
		const zen::Vector3f x{ 1.0f, 0.0f, 0.0f };
		const zen::Vector3f y{ 0.0f, 1.0f, 0.0f };
		const zen::Vector3f z{ 0.0f, 0.0f, 1.0f };
		EXPECT_EQ(zen::Vector3f::Cross(x, y), z);
		EXPECT_EQ(zen::Vector3f::Cross(y, x), -z);
		EXPECT_FLOAT_EQ(zen::Vector3f::Dot(zen::Vector3f(2.0f, -3.0f, 4.0f), zen::Vector3f(-5.0f, 6.0f, 7.0f)), 0.0f);
		EXPECT_FLOAT_EQ(zen::Vector3f::Dot(x, y), 0.0f);

		EXPECT_EQ(
			zen::Vector3f::Lerp(zen::Vector3f(2.0f, 4.0f, 8.0f), zen::Vector3f(6.0f, 0.0f, -4.0f), 0.25f),
			zen::Vector3f(3.0f, 3.0f, 5.0f));
		EXPECT_EQ(
			zen::Vector3f::Lerp(zen::Vector3f::Zero, zen::Vector3f::One, -1.0f),
			zen::Vector3f(-1.0f));

		ExpectVector3Near(
			zen::Vector3f::Reflect(zen::Vector3f(1.0f, -1.0f, 0.0f), y),
			zen::Vector3f(1.0f, 1.0f, 0.0f));
		EXPECT_NEAR(zen::Vector3f::AngleBetween(x, y), zen::Math::Pi * 0.5f, TightTolerance);
		EXPECT_NEAR(zen::Vector3f::AngleBetween(x, x * 7.0f), 0.0f, TightTolerance);
		EXPECT_NEAR(zen::Vector3f::AngleBetween(x, -x), zen::Math::Pi, TightTolerance);
	}

	TEST(Vector3fTest, OperationsMatchDirectXMath)
	{
		const zen::Vector3f first{ 2.3f, -4.1f, 0.7f };
		const zen::Vector3f second{ -1.2f, 3.4f, 5.6f };
		const DirectX::XMVECTOR directXFirst =
			DirectX::XMVectorSet(first.GetX(), first.GetY(), first.GetZ(), 0.0f);
		const DirectX::XMVECTOR directXSecond =
			DirectX::XMVectorSet(second.GetX(), second.GetY(), second.GetZ(), 0.0f);

		DirectX::XMFLOAT3 expectedCross;
		DirectX::XMStoreFloat3(&expectedCross, DirectX::XMVector3Cross(directXFirst, directXSecond));
		ExpectVector3Near(
			zen::Vector3f::Cross(first, second),
			zen::Vector3f(expectedCross.x, expectedCross.y, expectedCross.z));

		EXPECT_NEAR(
			zen::Vector3f::Dot(first, second),
			DirectX::XMVectorGetX(DirectX::XMVector3Dot(directXFirst, directXSecond)),
			TightTolerance);
		EXPECT_NEAR(
			first.Length(),
			DirectX::XMVectorGetX(DirectX::XMVector3Length(directXFirst)),
			TightTolerance);

		DirectX::XMFLOAT3 expectedNormalized;
		DirectX::XMStoreFloat3(&expectedNormalized, DirectX::XMVector3Normalize(directXFirst));
		ExpectVector3Near(
			first.NormalizedUnsafe(),
			zen::Vector3f(expectedNormalized.x, expectedNormalized.y, expectedNormalized.z));
	}
}
