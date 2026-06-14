#include <gtest/gtest.h>

#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>

namespace
{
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
}
