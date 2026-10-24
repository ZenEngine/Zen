#include "TestWorld.h"
#include <ZnPlacementCook/PlacementGeometry.h>
#include <cmath>
#include <gtest/gtest.h>

// 整数幾何(§6.2「接地・交差判定」)。双一次・法線・交差・四元数パック。
namespace
{
	using namespace zen;
	using namespace zen::test;
}

TEST(PlacementGeometry, BilinearHeightAndNormalOnPlane)
{
	TestWorld world{};
	world.Build(1, 1, [](float x, float) { return 10.0f + x * 0.25f; }); // 14° の斜面
	Fixed y{};
	ASSERT_TRUE(PlacementSampleHeight(world.view, F(40.0f), F(50.0f), y));
	EXPECT_NEAR(FF(y), 20.0f, 0.01f);
	ASSERT_TRUE(PlacementSampleHeight(world.view, F(41.0f), F(50.0f), y));
	EXPECT_NEAR(FF(y), 20.25f, 0.01f);
	const FixedVec3 n{ PlacementSampleNormal(world.view, F(40.0f), F(50.0f)) };
	const float len{ std::sqrt(FF(n.x) * FF(n.x) + FF(n.y) * FF(n.y) + FF(n.z) * FF(n.z)) };
	EXPECT_NEAR(len, 1.0f, 2e-3f);
	EXPECT_LT(FF(n.x), 0.0f); // +x で上がる → 法線は −x
	EXPECT_NEAR(FF(PlacementNormalSlopeTan(n)), 0.25f, 5e-3f);
	// 範囲外は clamp(false にならない)、層なしは false
	PlacementWorldDataView empty{};
	EXPECT_FALSE(PlacementSampleHeight(empty, 0, 0, y));
	const FixedVec3 up{ PlacementSampleNormal(empty, 0, 0) };
	EXPECT_EQ(up.y, kFixedOne);
}

TEST(PlacementGeometry, ColliderOverlapAndProtrusion)
{
	PlacementSpeciesDesc s{};
	s.collider = PlacementColliderShape::Capsule;
	s.colliderRadius = F(1.0f);
	s.colliderHalfHeight = F(3.0f);
	const PlacementCollider a{ MakePlacementCollider(s, F(10.0f), F(0.0f), F(10.0f), kFixedOne) };
	const PlacementCollider b{ MakePlacementCollider(s, F(11.5f), F(0.0f), F(10.0f), kFixedOne) };
	const PlacementCollider c{ MakePlacementCollider(s, F(12.5f), F(0.0f), F(10.0f), kFixedOne) };
	const PlacementCollider d{ MakePlacementCollider(s, F(11.5f), F(7.0f), F(10.0f), kFixedOne) }; // 上に離れている
	EXPECT_TRUE(PlacementCollidersOverlap(a, b));
	EXPECT_FALSE(PlacementCollidersOverlap(a, c));
	EXPECT_FALSE(PlacementCollidersOverlap(a, d));
	EXPECT_EQ(a.yMax - a.yMin, F(6.0f));
	const PlacementCollider scaled{ MakePlacementCollider(s, 0, 0, 0, F(2.0f)) };
	EXPECT_EQ(scaled.radius, F(2.0f));
	// セクタ (0,0) = [0,128)。x=127.5 r=1 ははみ出す(margin 0)、margin 1 なら収まる
	const PlacementCollider edge{ MakePlacementCollider(s, F(127.5f), 0, F(64.0f), kFixedOne) };
	EXPECT_TRUE(PlacementColliderProtrudes(edge, 0, 0, 0));
	EXPECT_FALSE(PlacementColliderProtrudes(edge, 0, 0, F(1.0f)));
	EXPECT_TRUE(PlacementColliderTouchesSector(edge, 1, 0));
	EXPECT_FALSE(PlacementColliderTouchesSector(a, 1, 0));
}

TEST(PlacementGeometry, QuaternionPackRoundTrip)
{
	for (int deg = 0; deg < 360; deg += 15)
	{
		const Fixed yaw{ F(static_cast<float>(deg) * 3.14159265f / 180.0f) };
		const FixedQuat q{ FixedQuatFromYaw(yaw) };
		const uint32_t packed{ PackSmallestThree(q) };
		const FixedQuat r{ UnpackSmallestThree(packed) };
		// 符号は省略成分が正になるよう揃うので、q または −q と近い
		const float dot{ FF(q.x) * FF(r.x) + FF(q.y) * FF(r.y) + FF(q.z) * FF(r.z) + FF(q.w) * FF(r.w) };
		EXPECT_NEAR(std::fabs(dot), 1.0f, 4e-3f) << deg;
	}
	// 法線整列: 法線 (sin 20°, cos 20°, 0) に +Y を向ける回転で up を回すと法線になる
	FixedVec3 n{};
	n.x = F(std::sin(20.0f * 3.14159265f / 180.0f));
	n.y = F(std::cos(20.0f * 3.14159265f / 180.0f));
	n.z = 0;
	const FixedQuat align{ FixedQuatFromUpToNormal(n) };
	// v' = q v q* で v = (0,1,0)
	const float qx{ FF(align.x) }, qy{ FF(align.y) }, qz{ FF(align.z) }, qw{ FF(align.w) };
	const float vx{ 2.0f * (qx * qy - qw * qz) };
	const float vy{ 1.0f - 2.0f * (qx * qx + qz * qz) };
	const float vz{ 2.0f * (qy * qz + qw * qx) };
	EXPECT_NEAR(vx, FF(n.x), 5e-3f);
	EXPECT_NEAR(vy, FF(n.y), 5e-3f);
	EXPECT_NEAR(vz, FF(n.z), 5e-3f);
	// alignToNormal 0 = yaw だけ、1 = 完全整列(パック後の差で確認)
	PlacementRulesDesc rules{};
	rules.alignToNormal = 0;
	EXPECT_EQ(PlacementComputeRotation(rules, n, 0), PackSmallestThree(FixedQuatFromYaw(0)));
	rules.alignToNormal = kFixedOne;
	EXPECT_NE(PlacementComputeRotation(rules, n, 0), PackSmallestThree(FixedQuatFromYaw(0)));
}
