#pragma once

#include <gtest/gtest.h>

#include <ZnCore/Math/Vector3.h>

namespace zen::tests
{
	inline constexpr float TightTolerance = 1.0e-6f;
	inline constexpr float GeometryTolerance = 1.0e-5f;

	inline void ExpectVector3Near(
		const Vector3f& actual,
		const Vector3f& expected,
		float tolerance = TightTolerance)
	{
		EXPECT_NEAR(actual.GetX(), expected.GetX(), tolerance);
		EXPECT_NEAR(actual.GetY(), expected.GetY(), tolerance);
		EXPECT_NEAR(actual.GetZ(), expected.GetZ(), tolerance);
	}
}
