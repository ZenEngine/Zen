#include <cstdint>
#include <ZnCore/Math/BoxSphereBound.h>
#include <gtest/gtest.h>

#include <ZnCore/Math/Frustum.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Plane.h>
#include <ZnCore/Math/Vector3.h>

#include <cmath>

namespace
{
	// 右手系・reverse-Z・**無限遠 far** の透視投影(エンジンの標準)。
	// far が無限なので、抽出される「z' >= 0」の平面は法線が退化する = 縮退の扱いが試される。
	zen::Matrix44f MakeViewProjection(const float nearPlane = 0.1f)
	{
		const zen::Matrix44f projection{
			zen::Matrix44f::PerspectiveInfiniteReverseRh(1.0f /*rad*/, 16.0f / 9.0f, nearPlane) };
		// view は identity(カメラは原点・-Z 方向を向く右手系)。
		return projection * zen::Matrix44f::Identity;
	}
}

TEST(FrustumTest, InfiniteFarPlaneDegeneratesToAlwaysInside)
{
	const zen::Frustum frustum{
		zen::Frustum::FromViewProjection<zen::DepthConvention::Reversed>(MakeViewProjection()) };

	for (int32_t i = 0; i < zen::Frustum::Count; ++i)
	{
		const zen::Vector3f normal{ frustum.GetPlane(static_cast<zen::Frustum::PlaneIndex>(i)).GetNormal() };
		const float length{ std::sqrt(
			normal.GetX() * normal.GetX() + normal.GetY() * normal.GetY() + normal.GetZ() * normal.GetZ()) };
		EXPECT_FALSE(std::isnan(length));

		if (i == zen::Frustum::Far)
		{
			// 無限遠 far: 法線が退化 → 「常に内側」の平面(0,0,0,1)へ落ちる(0 除算で NaN にしない)。
			EXPECT_FLOAT_EQ(length, 0.0f);
			EXPECT_FLOAT_EQ(frustum.GetPlane(zen::Frustum::Far).GetDistance(), 1.0f);
		}
		else
		{
			EXPECT_NEAR(length, 1.0f, 1e-5f);
		}
	}
}

TEST(FrustumTest, DepthConventionSwapsNearAndFar)
{
	const zen::Matrix44f viewProjection{ MakeViewProjection() };

	// 同じ行列でも、深度規約が違えば near/far の**中身が入れ替わる**(平面の集合としては同じ)。
	const zen::Frustum reversed{
		zen::Frustum::FromViewProjection<zen::DepthConvention::Reversed>(viewProjection) };
	const zen::Frustum standard{
		zen::Frustum::FromViewProjection<zen::DepthConvention::Standard>(viewProjection) };

	EXPECT_EQ(reversed.GetPlane(zen::Frustum::Near).GetCoefficients(),
		standard.GetPlane(zen::Frustum::Far).GetCoefficients());
	EXPECT_EQ(reversed.GetPlane(zen::Frustum::Far).GetCoefficients(),
		standard.GetPlane(zen::Frustum::Near).GetCoefficients());

	// 判定は 6 枚全部を見るので、規約を間違えてもカリング結果自体は変わらない(名前だけが嘘になる)。
	const zen::Vector3f front{ 0.0f, 0.0f, -10.0f };
	EXPECT_EQ(reversed.Contains(front), standard.Contains(front));
}

TEST(FrustumTest, ContainsPointInsideAndRejectsOutside)
{
	const zen::Frustum frustum{
		zen::Frustum::FromViewProjection<zen::DepthConvention::Reversed>(MakeViewProjection()) };

	// カメラ前方(-Z)の点は内側。
	EXPECT_TRUE(frustum.Contains(zen::Vector3f{ 0.0f, 0.0f, -10.0f }));
	// 背後は外側(z' <= w の平面に落ちる)。
	EXPECT_FALSE(frustum.Contains(zen::Vector3f{ 0.0f, 0.0f, 10.0f }));
	// 真横に大きく外れた点は外側。
	EXPECT_FALSE(frustum.Contains(zen::Vector3f{ 100.0f, 0.0f, -10.0f }));
	// **無限遠 far は無いので、どれだけ遠くても内側**(退化平面が常に可視のため)。
	EXPECT_TRUE(frustum.Contains(zen::Vector3f{ 0.0f, 0.0f, -1.0e6f }));
}

TEST(FrustumTest, SphereAndBoxTestsAreConservative)
{
	const zen::Frustum frustum{
		zen::Frustum::FromViewProjection<zen::DepthConvention::Reversed>(MakeViewProjection()) };

	// 中心は外だが半径で視錐台に触れる球 → 交差(取りこぼさない)。
	EXPECT_TRUE(frustum.Intersects(zen::Vector3f{ 30.0f, 0.0f, -10.0f }, 40.0f));
	// 完全に外の球。
	EXPECT_FALSE(frustum.Intersects(zen::Vector3f{ 0.0f, 0.0f, 10.0f }, 1.0f));

	// AABB: 前方の箱は可視、背後の箱は不可視。
	zen::BoxSphereBounds visible{};
	visible.center = zen::Vector3f{ 0.0f, 0.0f, -10.0f };
	visible.boxHalfExtent = zen::Vector3f{ 1.0f, 1.0f, 1.0f };
	visible.sphereRadius = 1.732f;
	EXPECT_TRUE(frustum.Intersects(visible));

	zen::BoxSphereBounds behind{};
	behind.center = zen::Vector3f{ 0.0f, 0.0f, 10.0f };
	behind.boxHalfExtent = zen::Vector3f{ 1.0f, 1.0f, 1.0f };
	behind.sphereRadius = 1.732f;
	EXPECT_FALSE(frustum.Intersects(behind));
}

TEST(PlaneTest, TryNormalizeFailsOnDegenerateAndKeepsValue)
{
	zen::Plane degenerate{ 0.0f, 0.0f, 0.0f, 5.0f };
	EXPECT_FALSE(degenerate.TryNormalize());
	EXPECT_FLOAT_EQ(degenerate.GetDistance(), 5.0f); // 失敗時は値を変えない

	zen::Plane plane{ 0.0f, 0.0f, 2.0f, 4.0f };
	EXPECT_TRUE(plane.TryNormalize());
	EXPECT_FLOAT_EQ(plane.GetNormal().GetZ(), 1.0f);
	EXPECT_FLOAT_EQ(plane.GetDistance(), 2.0f); // d も同じ係数で割られる

	// 符号付き距離: 法線側が正。
	EXPECT_FLOAT_EQ(plane.SignedDistance(zen::Vector3f{ 0.0f, 0.0f, 1.0f }), 3.0f);
	EXPECT_FLOAT_EQ(plane.SignedDistance(zen::Vector3f{ 0.0f, 0.0f, -3.0f }), -1.0f);
}
