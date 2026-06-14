#include <gtest/gtest.h>

#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Transform.h>
#include <ZnCore/Math/Vector3.h>

namespace
{
	TEST(TransformTest, IdentityGettersSettersEqualityAndMatrixConversionAreCorrect)
	{
		EXPECT_EQ(zen::Transform::Identity.GetLocation(), zen::Vector3f::Zero);
		EXPECT_EQ(zen::Transform::Identity.GetRotation(), zen::Quaternion::Identity);
		EXPECT_EQ(zen::Transform::Identity.GetScale(), zen::Vector3f::One);
		EXPECT_EQ(zen::Transform::Identity.ToMatrixWithScale(), zen::Matrix44f::Identity);

		zen::Transform value{
			zen::Vector3f(1.0f, 2.0f, 3.0f),
			zen::Quaternion::FromRotationY(0.4f),
			zen::Vector3f(2.0f, 3.0f, 4.0f)
		};
		EXPECT_EQ(value.GetLocation(), zen::Vector3f(1.0f, 2.0f, 3.0f));
		EXPECT_EQ(value.GetRotation(), zen::Quaternion::FromRotationY(0.4f));
		EXPECT_EQ(value.GetScale(), zen::Vector3f(2.0f, 3.0f, 4.0f));
		EXPECT_EQ(
			value.ToMatrixWithScale(),
			zen::Matrix44f::FromScaleRotationTranslation(value.GetScale(), value.GetRotation(), value.GetLocation()));

		zen::Transform changed = value;
		EXPECT_EQ(changed, value);
		changed.SetLocation(zen::Vector3f(-1.0f, -2.0f, -3.0f));
		EXPECT_NE(changed, value);
		changed.SetLocation(value.GetLocation());
		changed.SetRotation(zen::Quaternion::FromRotationZ(0.2f));
		EXPECT_NE(changed, value);
		changed.SetRotation(value.GetRotation());
		changed.SetScale(zen::Vector3f::One);
		EXPECT_NE(changed, value);
		EXPECT_FALSE(value != value);
	}
}
