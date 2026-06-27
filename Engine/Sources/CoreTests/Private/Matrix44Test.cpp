#include <gtest/gtest.h>

#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>

#include <DirectXMath.h>

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>

namespace
{
	void ExpectMatrixNearDirectXMath(
		const zen::Matrix44f& actual,
		DirectX::FXMMATRIX expected,
		float tolerance = 2.0e-5f)
	{
		static_assert(sizeof(zen::Matrix44f) == sizeof(float) * 16);
		const auto actualValues = std::bit_cast<std::array<float, 16>>(actual);
		DirectX::XMFLOAT4X4 expectedValues;
		DirectX::XMStoreFloat4x4(&expectedValues, expected);
		const float* expectedData = &expectedValues.m[0][0];

		for (size_t index = 0; index < actualValues.size(); ++index)
		{
			EXPECT_NEAR(actualValues[index], expectedData[index], tolerance) << "index=" << index;
		}
	}

	DirectX::XMMATRIX LoadAsDirectXMatrix(const zen::Matrix44f& matrix)
	{
		const std::array<float, 16> values{
			std::bit_cast<std::array<float, 16>>(matrix)
		};
		return DirectX::XMMATRIX{
			DirectX::XMLoadFloat4(reinterpret_cast<const DirectX::XMFLOAT4*>(values.data() + 0)),
			DirectX::XMLoadFloat4(reinterpret_cast<const DirectX::XMFLOAT4*>(values.data() + 4)),
			DirectX::XMLoadFloat4(reinterpret_cast<const DirectX::XMFLOAT4*>(values.data() + 8)),
			DirectX::XMLoadFloat4(reinterpret_cast<const DirectX::XMFLOAT4*>(values.data() + 12))
		};
	}

	zen::Matrix44f MakeMatrix(const std::array<float, 16>& values)
	{
		static_assert(std::is_trivially_copyable_v<zen::Matrix44f>);
		return std::bit_cast<zen::Matrix44f>(values);
	}

	TEST(Matrix44fTest, IdentityZeroAndFactoriesHaveStableEquality)
	{
		EXPECT_EQ(zen::Matrix44f::Identity, zen::Matrix44f::FromRotationX(0.0f));
		EXPECT_EQ(zen::Matrix44f::Identity, zen::Matrix44f::FromRotationY(0.0f));
		EXPECT_EQ(zen::Matrix44f::Identity, zen::Matrix44f::FromRotationZ(0.0f));
		EXPECT_NE(zen::Matrix44f::Identity, zen::Matrix44f::Zero);
		EXPECT_FALSE(zen::Matrix44f::Identity != zen::Matrix44f::Identity);

		EXPECT_EQ(
			zen::Matrix44f::Identity,
			zen::Matrix44f::FromScaleRotationTranslation(
				zen::Vector3f::One,
				zen::Quaternion::Identity,
				zen::Vector3f::Zero));
	}

	TEST(Matrix44fTest, FactoriesReactToEveryInputAndEquivalentRotationsAgree)
	{
		const float angle = 0.63f;
		EXPECT_EQ(
			zen::Matrix44f::FromRotationX(angle),
			zen::Matrix44f::FromScaleRotationTranslation(
				zen::Vector3f::One,
				zen::Quaternion::FromRotationX(angle),
				zen::Vector3f::Zero));
		EXPECT_EQ(
			zen::Matrix44f::FromRotationY(angle),
			zen::Matrix44f::FromScaleRotationTranslation(
				zen::Vector3f::One,
				zen::Quaternion::FromRotationY(angle),
				zen::Vector3f::Zero));
		EXPECT_EQ(
			zen::Matrix44f::FromRotationZ(angle),
			zen::Matrix44f::FromScaleRotationTranslation(
				zen::Vector3f::One,
				zen::Quaternion::FromRotationZ(angle),
				zen::Vector3f::Zero));

		const auto perspective = zen::Matrix44f::PerspectiveInfiniteReverseRh(1.0f, 1.5f, 0.1f);
		EXPECT_EQ(perspective, perspective);
		EXPECT_NE(perspective, zen::Matrix44f::PerspectiveInfiniteReverseRh(0.9f, 1.5f, 0.1f));
		EXPECT_NE(perspective, zen::Matrix44f::PerspectiveInfiniteReverseRh(1.0f, 1.6f, 0.1f));
		EXPECT_NE(perspective, zen::Matrix44f::PerspectiveInfiniteReverseRh(1.0f, 1.5f, 0.2f));

		const auto srt = zen::Matrix44f::FromScaleRotationTranslation(
			zen::Vector3f(2.0f, 3.0f, 4.0f),
			zen::Quaternion::FromEulerZXYEx(0.2f, 0.4f, -0.7f),
			zen::Vector3f(5.0f, 6.0f, 7.0f));
		EXPECT_NE(srt, zen::Matrix44f::Identity);
		EXPECT_NE(srt, zen::Matrix44f::FromScaleRotationTranslation(
			zen::Vector3f(2.0f, 3.0f, 4.0f),
			zen::Quaternion::FromEulerZXYEx(0.2f, 0.4f, -0.7f),
			zen::Vector3f(5.0f, 6.0f, 8.0f)));
	}

	TEST(Matrix44fTest, ScaleRotationTranslationMatchesDirectXMath)
	{
		const zen::Vector3f scale{ 2.0f, 3.0f, 4.0f };
		const zen::Quaternion rotation = zen::Quaternion::FromEulerZXYEx(0.2f, -0.4f, 0.7f);
		const zen::Vector3f translation{ 5.0f, -6.0f, 7.0f };
		const DirectX::XMVECTOR directXScale =
			DirectX::XMVectorSet(scale.GetX(), scale.GetY(), scale.GetZ(), 0.0f);
		const DirectX::XMVECTOR directXRotation =
			DirectX::XMVectorSet(rotation.GetX(), rotation.GetY(), rotation.GetZ(), rotation.GetW());
		const DirectX::XMVECTOR directXTranslation =
			DirectX::XMVectorSet(translation.GetX(), translation.GetY(), translation.GetZ(), 0.0f);

		ExpectMatrixNearDirectXMath(
			zen::Matrix44f::FromScaleRotationTranslation(scale, rotation, translation),
			DirectX::XMMatrixAffineTransformation(
				directXScale,
				DirectX::XMVectorZero(),
				directXRotation,
				directXTranslation));
	}

	TEST(Matrix44fTest, MultiplicationMatchesDirectXMathWithColumnVectorConvention)
	{
		const zen::Matrix44f first = zen::Matrix44f::FromScaleRotationTranslation(
			zen::Vector3f{ 2.0f, -3.0f, 0.75f },
			zen::Quaternion::FromEulerZXYEx(0.4f, -0.7f, 1.1f),
			zen::Vector3f{ 12.0f, -5.0f, 3.0f });
		const zen::Matrix44f second = zen::Matrix44f::FromScaleRotationTranslation(
			zen::Vector3f{ -1.5f, 0.5f, 4.0f },
			zen::Quaternion::FromEulerZXYEx(-0.2f, 0.9f, -1.4f),
			zen::Vector3f{ -7.0f, 8.0f, 2.0f });

		const DirectX::XMMATRIX directXFirst{ LoadAsDirectXMatrix(first) };
		const DirectX::XMMATRIX directXSecond{ LoadAsDirectXMatrix(second) };

		ExpectMatrixNearDirectXMath(
			first * second,
			DirectX::XMMatrixMultiply(directXSecond, directXFirst),
			3.0e-5f);
	}

	TEST(Matrix44fTest, InverseFastMatchesDirectXMathForCommonMatrices)
	{
		const std::array<zen::Matrix44f, 4> matrices{
			zen::Matrix44f::Identity,
			zen::Matrix44f::FromScaleRotationTranslation(
				zen::Vector3f{ 2.0f, -3.0f, 0.75f },
				zen::Quaternion::FromEulerZXYEx(0.4f, -0.7f, 1.1f),
				zen::Vector3f{ 12.0f, -5.0f, 3.0f }),
			zen::Matrix44f::PerspectiveInfiniteReverseRh(1.1f, 1.7f, 0.05f),
			MakeMatrix({
				4.0f, 0.2f, -0.3f, 0.4f,
				-0.1f, 3.5f, 0.6f, -0.2f,
				0.5f, -0.4f, 2.8f, 0.3f,
				-0.2f, 0.7f, 0.1f, 3.2f
			})
		};

		for (size_t index = 0; index < matrices.size(); ++index)
		{
			const DirectX::XMMATRIX directXMatrix{ LoadAsDirectXMatrix(matrices[index]) };
			const DirectX::XMMATRIX directXInverse{
				DirectX::XMMatrixInverse(nullptr, directXMatrix)
			};
			ExpectMatrixNearDirectXMath(matrices[index].InverseFast(), directXInverse, 3.0e-4f);
		}
	}

	TEST(Matrix44fTest, InverseFastProducesNonFiniteValuesForSingularMatrix)
	{
		const zen::Matrix44f inverse{ zen::Matrix44f::Zero.InverseFast() };
		const std::array<float, 16> values{
			std::bit_cast<std::array<float, 16>>(inverse)
		};

		bool hasNonFiniteValue{ false };
		for (const float value : values)
		{
			hasNonFiniteValue |= !std::isfinite(value);
		}
		EXPECT_TRUE(hasNonFiniteValue);
	}
}
