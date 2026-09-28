#include "MathTestHelpers.h"

#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>

#include <DirectXMath.h>

#include <array>
#include <cstddef>
#include <cmath>
#include <limits>

namespace
{
	using zen::tests::ExpectVector3Near;
	using zen::tests::GeometryTolerance;

	void ExpectVectorNearDirectXMath(const zen::Vector3f& actual, DirectX::FXMVECTOR expected)
	{
		DirectX::XMFLOAT3 expectedValues;
		DirectX::XMStoreFloat3(&expectedValues, expected);
		EXPECT_NEAR(actual.GetX(), expectedValues.x, 2.0e-5f);
		EXPECT_NEAR(actual.GetY(), expectedValues.y, 2.0e-5f);
		EXPECT_NEAR(actual.GetZ(), expectedValues.z, 2.0e-5f);
	}

	TEST(QuaternionTest, ConstructionEqualityConjugationAndIdentityAreCorrect)
	{
		const zen::Quaternion initialized{ zen::forceinit };
		EXPECT_EQ(initialized, zen::Quaternion::Identity);
		const zen::Quaternion value{ 1.0f, -2.0f, 3.0f, -4.0f };
		EXPECT_FLOAT_EQ(value.GetX(), 1.0f);
		EXPECT_FLOAT_EQ(value.GetY(), -2.0f);
		EXPECT_FLOAT_EQ(value.GetZ(), 3.0f);
		EXPECT_FLOAT_EQ(value.GetW(), -4.0f);
		EXPECT_EQ(value.Conjugated(), zen::Quaternion(-1.0f, 2.0f, -3.0f, -4.0f));
		EXPECT_EQ(value * zen::Quaternion::Identity, value);
		EXPECT_EQ(zen::Quaternion::Identity * value, value);
		EXPECT_NE(value, value.Conjugated());
		EXPECT_FALSE(value != value);
	}

	TEST(QuaternionTest, LengthAndNormalizationFallBackOnZeroAndNonFinite)
	{
		const zen::Quaternion value{ 1.0f, -2.0f, 3.0f, -4.0f }; // 長さ² = 30
		EXPECT_FLOAT_EQ(value.LengthSquared(), 30.0f);
		EXPECT_FLOAT_EQ(value.Length(), std::sqrt(30.0f));
		EXPECT_FALSE(value.IsNormalized());
		EXPECT_TRUE(value.NormalizedUnsafe().IsNormalized());
		EXPECT_TRUE(zen::Quaternion::Identity.IsNormalized());

		const zen::Quaternion fallback{ zen::Quaternion::FromRotationY(0.5f) };
		const zen::Quaternion normalized{ value.NormalizedOr(fallback) };
		const float inv{ 1.0f / std::sqrt(30.0f) };
		EXPECT_NEAR(normalized.GetX(), 1.0f * inv, 1.0e-6f);
		EXPECT_NEAR(normalized.GetY(), -2.0f * inv, 1.0e-6f);
		EXPECT_NEAR(normalized.GetZ(), 3.0f * inv, 1.0e-6f);
		EXPECT_NEAR(normalized.GetW(), -4.0f * inv, 1.0e-6f);
		ASSERT_TRUE(value.TryNormalized().has_value());
		EXPECT_EQ(*value.TryNormalized(), normalized);

		// ゼロ長・NaN・inf は fallback(黙って Identity にしない)。
		const zen::Quaternion zero{ 0.0f, 0.0f, 0.0f, 0.0f };
		EXPECT_EQ(zero.NormalizedOr(fallback), fallback);
		EXPECT_FALSE(zero.TryNormalized().has_value());
		const float nan{ std::numeric_limits<float>::quiet_NaN() };
		const float inf{ std::numeric_limits<float>::infinity() };
		EXPECT_EQ(zen::Quaternion(nan, 0.0f, 0.0f, 1.0f).NormalizedOr(fallback), fallback);
		EXPECT_EQ(zen::Quaternion(0.0f, inf, 0.0f, 1.0f).NormalizedOr(fallback), fallback);
	}

	TEST(QuaternionTest, AxisRotationsRotateVectorsWithRightHandedSigns)
	{
		const float halfPi = zen::Math::Pi * 0.5f;
		ExpectVector3Near(
			zen::Quaternion::FromRotationX(halfPi).RotateVector(zen::Vector3f::Up),
			zen::Vector3f::Backward,
			GeometryTolerance);
		ExpectVector3Near(
			zen::Quaternion::FromRotationY(halfPi).RotateVector(zen::Vector3f::Forward),
			zen::Vector3f::Left,
			GeometryTolerance);
		ExpectVector3Near(
			zen::Quaternion::FromRotationZ(halfPi).RotateVector(zen::Vector3f::Right),
			zen::Vector3f::Up,
			GeometryTolerance);
	}

	TEST(QuaternionTest, MultiplicationComposesRotationsInDocumentedOrder)
	{
		const auto x = zen::Quaternion::FromRotationX(0.37f);
		const auto y = zen::Quaternion::FromRotationY(-0.81f);
		const zen::Vector3f input{ 0.2f, -0.7f, 1.1f };
		ExpectVector3Near(
			(y * x).RotateVector(input),
			y.RotateVector(x.RotateVector(input)),
			GeometryTolerance);

		const auto product = x * y;
		const auto inverse = product.Conjugated();
		ExpectVector3Near(inverse.RotateVector(product.RotateVector(input)), input, GeometryTolerance);
	}

	TEST(QuaternionTest, EulerConversionRoundTripsRegularAndGimbalLockCases)
	{
		const std::array<zen::Vector3f, 4> angles{
			zen::Vector3f{ 0.2f, -0.4f, 0.7f },
			zen::Vector3f{ -0.8f, 0.3f, -1.1f },
			zen::Vector3f{ zen::Math::Pi * 0.5f, 0.4f, -0.6f },
			zen::Vector3f{ -zen::Math::Pi * 0.5f, -0.2f, 0.9f }
		};

		for (size_t index = 0; index < angles.size(); ++index)
		{
			const auto& angle = angles[index];
			const auto original = zen::Quaternion::FromEulerZXYEx(angle.GetX(), angle.GetY(), angle.GetZ());
			const auto recovered = original.ToEulerZXYEx();
			const auto reconstructed = zen::Quaternion::FromEulerZXYEx(recovered.GetX(), recovered.GetY(), recovered.GetZ());
			const zen::Vector3f probe{ 0.31f, -0.57f, 0.73f };
			const float tolerance = index < 2 ? 3.0e-5f : 3.0e-4f;
			ExpectVector3Near(reconstructed.RotateVector(probe), original.RotateVector(probe), tolerance);
		}
	}

	TEST(QuaternionTest, AxisRotationsMatchDirectXMathRightHandedYUpConvention)
	{
		const std::array<zen::Vector3f, 4> vectors{
			zen::Vector3f::Right,
			zen::Vector3f::Up,
			zen::Vector3f::Forward,
			zen::Vector3f{ 0.31f, -0.57f, 0.73f }
		};
		const std::array<zen::Quaternion, 4> rotations{
			zen::Quaternion::FromRotationX(zen::Math::Pi * 0.5f),
			zen::Quaternion::FromRotationY(-0.73f),
			zen::Quaternion::FromRotationZ(1.21f),
			zen::Quaternion::FromEulerZXYEx(0.2f, -0.4f, 0.7f)
		};

		for (const auto& rotation : rotations)
		{
			const DirectX::XMVECTOR directXRotation = DirectX::XMVectorSet(
				rotation.GetX(),
				rotation.GetY(),
				rotation.GetZ(),
				rotation.GetW());
			for (const auto& vector : vectors)
			{
				const DirectX::XMVECTOR directXVector =
					DirectX::XMVectorSet(vector.GetX(), vector.GetY(), vector.GetZ(), 0.0f);
				ExpectVectorNearDirectXMath(
					rotation.RotateVector(vector),
					DirectX::XMVector3Rotate(directXVector, directXRotation));
			}
		}
	}

	TEST(QuaternionTest, ProductsMatchDirectXMathRotationComposition)
	{
		const auto first = zen::Quaternion::FromEulerZXYEx(0.23f, -0.51f, 0.82f);
		const auto second = zen::Quaternion::FromEulerZXYEx(-0.41f, 0.37f, -0.19f);
		const auto zenProduct = first * second;

		const DirectX::XMVECTOR directXFirst =
			DirectX::XMVectorSet(first.GetX(), first.GetY(), first.GetZ(), first.GetW());
		const DirectX::XMVECTOR directXSecond =
			DirectX::XMVectorSet(second.GetX(), second.GetY(), second.GetZ(), second.GetW());
		const DirectX::XMVECTOR directXProduct = DirectX::XMQuaternionMultiply(directXSecond, directXFirst);
		const zen::Vector3f probe{ 0.31f, -0.57f, 0.73f };
		const DirectX::XMVECTOR directXProbe =
			DirectX::XMVectorSet(probe.GetX(), probe.GetY(), probe.GetZ(), 0.0f);

		ExpectVectorNearDirectXMath(
			zenProduct.RotateVector(probe),
			DirectX::XMVector3Rotate(directXProbe, directXProduct));
	}
	// FromLookRotation: ローカル +Z → forward、+Y → up(直交化後)。正規化・直交性・退化(up と平行)を確かめる。
	TEST(QuaternionTest, FromLookRotationMapsLocalAxesToForwardAndUp)
	{
		const zen::Vector3f forward{ 1.0f, 2.0f, -0.5f };
		const zen::Vector3f up{ 0.0f, 1.0f, 0.0f };
		const zen::Quaternion rotation{ zen::Quaternion::FromLookRotation(forward, up) };
		const zen::Vector3f expectedForward{ forward / forward.Length() };
		ExpectVector3Near(rotation.RotateVector(zen::Vector3f{ 0.0f, 0.0f, 1.0f }), expectedForward, 1.0e-5f);
		// +Y は forward に直交し、up 側を向く(forward と up の張る面の中)。
		const zen::Vector3f mappedUp{ rotation.RotateVector(zen::Vector3f{ 0.0f, 1.0f, 0.0f }) };
		EXPECT_NEAR(zen::Vector3f::Dot(mappedUp, expectedForward), 0.0f, 1.0e-5f);
		EXPECT_GT(zen::Vector3f::Dot(mappedUp, up), 0.0f);
		EXPECT_NEAR(zen::Vector3f::Dot(zen::Vector3f::Cross(expectedForward, up), mappedUp), 0.0f, 1.0e-5f);
		// +X = up × forward(右手系でも左手系でも同じ式 = 行列式 +1 の回転)。
		const zen::Vector3f right{ zen::Vector3f::Cross(up, expectedForward) };
		ExpectVector3Near(rotation.RotateVector(zen::Vector3f{ 1.0f, 0.0f, 0.0f }), right / right.Length(), 1.0e-5f);
		const float norm{ rotation.Dot(rotation) };
		EXPECT_NEAR(norm, 1.0f, 1.0e-5f);

		// 既定の向き(forward = +Z, up = +Y)は単位回転。
		const zen::Quaternion identity{ zen::Quaternion::FromLookRotation(zen::Vector3f{ 0.0f, 0.0f, 3.0f }, up) };
		ExpectVector3Near(identity.RotateVector(zen::Vector3f{ 0.3f, -0.2f, 0.7f }), zen::Vector3f{ 0.3f, -0.2f, 0.7f }, 1.0e-5f);

		// up と平行な forward でも壊れない(真上を向く)。
		const zen::Quaternion straightUp{ zen::Quaternion::FromLookRotation(up, up) };
		ExpectVector3Near(straightUp.RotateVector(zen::Vector3f{ 0.0f, 0.0f, 1.0f }), up, 1.0e-5f);

		// forward ゼロは単位回転。
		EXPECT_EQ(zen::Quaternion::FromLookRotation(zen::Vector3f{ 0.0f, 0.0f, 0.0f }, up), zen::Quaternion::Identity);
	}
}
