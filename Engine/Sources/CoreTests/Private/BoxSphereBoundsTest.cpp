#include <ZnCore/Math/BoxSphereBound.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>
#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>

// 境界ボリューム(箱 + 球)と、向きのある箱までの距離(テクスチャストリーミングの見積もりが使う)。
namespace
{
	using zen::BoxSphereBounds;
	using zen::Matrix44f;
	using zen::Quaternion;
	using zen::Vector3f;

	constexpr float kTolerance{ 1.0e-4f };
}

TEST(BoxSphereBoundsTest, FromMinMaxBuildsBoxAndEnclosingSphere)
{
	const BoxSphereBounds bounds{ BoxSphereBounds::FromMinMax(Vector3f{ -1.0f, 2.0f, -3.0f }, Vector3f{ 5.0f, 4.0f, 9.0f }) };
	EXPECT_NEAR(bounds.center.GetX(), 2.0f, kTolerance);
	EXPECT_NEAR(bounds.center.GetY(), 3.0f, kTolerance);
	EXPECT_NEAR(bounds.center.GetZ(), 3.0f, kTolerance);
	EXPECT_NEAR(bounds.boxHalfExtent.GetX(), 3.0f, kTolerance);
	EXPECT_NEAR(bounds.boxHalfExtent.GetY(), 1.0f, kTolerance);
	EXPECT_NEAR(bounds.boxHalfExtent.GetZ(), 6.0f, kTolerance);
	EXPECT_NEAR(bounds.sphereRadius, std::sqrt(9.0f + 1.0f + 36.0f), kTolerance) << "球は箱を包む球(半対角線)";
	EXPECT_NEAR(bounds.Min().GetX(), -1.0f, kTolerance);
	EXPECT_NEAR(bounds.Max().GetZ(), 9.0f, kTolerance);
}

// 軸平行の箱: 面の外・辺の外・角の外・内側。
TEST(BoxSphereBoundsTest, DistanceToAxisAlignedBox)
{
	const BoxSphereBounds box{ BoxSphereBounds::FromMinMax(Vector3f{ -1.0f, -2.0f, -3.0f }, Vector3f{ 1.0f, 2.0f, 3.0f }) };
	const Matrix44f identity{ Matrix44f::Identity };
	EXPECT_NEAR(zen::DistanceToOrientedBox(box, identity, Vector3f{ 0.0f, 0.0f, 0.0f }), 0.0f, kTolerance) << "内側は 0";
	EXPECT_NEAR(zen::DistanceToOrientedBox(box, identity, Vector3f{ 1.0f, 2.0f, 3.0f }), 0.0f, kTolerance) << "表面は 0";
	EXPECT_NEAR(zen::DistanceToOrientedBox(box, identity, Vector3f{ 4.0f, 0.0f, 0.0f }), 3.0f, kTolerance) << "面の外";
	EXPECT_NEAR(zen::DistanceToOrientedBox(box, identity, Vector3f{ 4.0f, 6.0f, 0.0f }), 5.0f, kTolerance) << "辺の外(3, 4)";
	EXPECT_NEAR(zen::DistanceToOrientedBox(box, identity, Vector3f{ -3.0f, -5.0f, -9.0f }), 7.0f, kTolerance) << "角の外(2, 3, 6)";
}

// 細長い箱(壁): 球だと「内側」になる位置でも、箱なら実際の距離が出る(テクスチャの見積もりが過大になっていた原因)。
TEST(BoxSphereBoundsTest, ThinWallIsNotInsideWhenTheEnclosingSphereIs)
{
	// 幅 20 m・高さ 4 m・厚さ 0.2 m の壁。包む球の半径は約 10.2 m。
	const BoxSphereBounds wall{ BoxSphereBounds::FromMinMax(Vector3f{ -10.0f, 0.0f, -0.1f }, Vector3f{ 10.0f, 4.0f, 0.1f }) };
	const Vector3f camera{ 0.0f, 2.0f, 5.0f }; // 壁の正面 5 m(壁の表面まで 4.9 m)
	const float sphereDistance{ (wall.center - camera).Length() - wall.sphereRadius };
	EXPECT_LT(sphereDistance, 0.0f) << "テストの前提: 球ではカメラが内側";
	EXPECT_NEAR(zen::DistanceToOrientedBox(wall, Matrix44f::Identity, camera), 4.9f, kTolerance);
}

// 回転・非一様な拡大・平行移動つき: ワールドで向きのある箱として、正確な距離になる。
TEST(BoxSphereBoundsTest, DistanceToRotatedAndNonUniformlyScaledBox)
{
	const BoxSphereBounds unit{ BoxSphereBounds::FromMinMax(Vector3f{ -1.0f, -1.0f, -1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f }) };
	// Y 軸まわり 90 度: ローカル X → ワールド −Z、ローカル Z → ワールド X。拡大 (10, 2, 0.5) → ワールドの箱は X ±0.5、Y ±2、Z ±10(中心 (100, 0, 0))。
	const Matrix44f transform{ Matrix44f::FromScaleRotationTranslation(Vector3f{ 10.0f, 2.0f, 0.5f },
		Quaternion::FromAxisAngle(Vector3f{ 0.0f, 1.0f, 0.0f }, zen::Math::Pi * 0.5f), Vector3f{ 100.0f, 0.0f, 0.0f }) };
	EXPECT_NEAR(zen::DistanceToOrientedBox(unit, transform, Vector3f{ 100.0f, 0.0f, 0.0f }), 0.0f, kTolerance);
	EXPECT_NEAR(zen::DistanceToOrientedBox(unit, transform, Vector3f{ 103.5f, 0.0f, 0.0f }), 3.0f, kTolerance) << "薄い向き(X ±0.5)";
	EXPECT_NEAR(zen::DistanceToOrientedBox(unit, transform, Vector3f{ 100.0f, 0.0f, 9.0f }), 0.0f, kTolerance) << "長い向きの内側(Z ±10)";
	EXPECT_NEAR(zen::DistanceToOrientedBox(unit, transform, Vector3f{ 100.0f, 0.0f, -14.0f }), 4.0f, kTolerance) << "長い向きの外";
	EXPECT_NEAR(zen::DistanceToOrientedBox(unit, transform, Vector3f{ 100.0f, 5.0f, 14.0f }), 5.0f, kTolerance) << "辺の外(Y 3, Z 4)";

	// 中心がずれた箱(ローカルの中心 (3, 0, 0)・半分の大きさ 1)を 2 倍に拡大: ワールドでは中心 (6, 0, 0)・半分の大きさ 2。
	const BoxSphereBounds offset{ BoxSphereBounds::FromMinMax(Vector3f{ 2.0f, -1.0f, -1.0f }, Vector3f{ 4.0f, 1.0f, 1.0f }) };
	const Matrix44f doubled{ Matrix44f::FromScaleRotationTranslation(Vector3f{ 2.0f, 2.0f, 2.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, 0.0f }) };
	EXPECT_NEAR(zen::DistanceToOrientedBox(offset, doubled, Vector3f{ 0.0f, 0.0f, 0.0f }), 4.0f, kTolerance);
	EXPECT_NEAR(zen::DistanceToOrientedBox(offset, doubled, Vector3f{ 11.0f, 0.0f, 0.0f }), 3.0f, kTolerance);
}

// 総当たりとの照合: 回転 + 非一様な拡大の箱を細かく標本化した最近点までの距離と一致する(式を別の方法で確かめる)。
TEST(BoxSphereBoundsTest, MatchesBruteForceNearestPoint)
{
	const BoxSphereBounds box{ BoxSphereBounds::FromMinMax(Vector3f{ -1.0f, 0.5f, -2.0f }, Vector3f{ 3.0f, 1.5f, 0.0f }) };
	const Matrix44f transform{ Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.5f, 4.0f, 0.25f },
		Quaternion::FromAxisAngle(Vector3f{ 0.6f, 0.0f, 0.8f }, 1.1f), Vector3f{ -7.0f, 2.0f, 5.0f }) };
	const Vector3f points[]{ Vector3f{ 0.0f, 0.0f, 0.0f }, Vector3f{ -7.0f, 9.0f, 5.0f }, Vector3f{ 12.0f, -3.0f, 1.0f }, Vector3f{ -9.0f, 3.0f, 6.0f } };
	constexpr int32_t kSteps{ 40 };
	for (const Vector3f& point : points)
	{
		float best{ 1.0e30f };
		for (int32_t ix{ 0 }; ix <= kSteps; ++ix)
		{
			for (int32_t iy{ 0 }; iy <= kSteps; ++iy)
			{
				for (int32_t iz{ 0 }; iz <= kSteps; ++iz)
				{
					const Vector3f local{ box.Min().GetX() + (box.Max().GetX() - box.Min().GetX()) * static_cast<float>(ix) / static_cast<float>(kSteps),
						box.Min().GetY() + (box.Max().GetY() - box.Min().GetY()) * static_cast<float>(iy) / static_cast<float>(kSteps),
						box.Min().GetZ() + (box.Max().GetZ() - box.Min().GetZ()) * static_cast<float>(iz) / static_cast<float>(kSteps) };
					const zen::Vector4f world{ transform * zen::Vector4f{ local.GetX(), local.GetY(), local.GetZ(), 1.0f } };
					best = (std::min)(best, (Vector3f{ world.GetX(), world.GetY(), world.GetZ() } - point).Length());
				}
			}
		}
		// 標本の間隔(ワールドで最大 0.1 程度)のぶんだけ総当たりが大きく出る。
		const float exact{ zen::DistanceToOrientedBox(box, transform, point) };
		EXPECT_LE(exact, best + kTolerance);
		EXPECT_GE(exact, best - 0.12f);
	}
}

// つぶれた軸(拡大 0)は、その軸のはみ出しを 0 とみなす(距離を短い側へ倒す = 見積もりが粗くなる側に倒れない)。
TEST(BoxSphereBoundsTest, CollapsedAxisIsIgnored)
{
	const BoxSphereBounds unit{ BoxSphereBounds::FromMinMax(Vector3f{ -1.0f, -1.0f, -1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f }) };
	const Matrix44f flattened{ Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 0.0f, 1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, 0.0f }) };
	EXPECT_NEAR(zen::DistanceToOrientedBox(unit, flattened, Vector3f{ 4.0f, 50.0f, 0.0f }), 3.0f, kTolerance);
}
