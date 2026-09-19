#include <ZnPhysics/PhysicsQueryScene.h>
#include <ZnPhysics/PhysicsTypes.h>
#include <ZnPhysics/PhysicsWorld.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>

#include <cmath>
#include <cstdint>
#include <gtest/gtest.h>
#include <vector>

// ボディ無し空間クエリ(PhysicsQueryScene)のヘッドレス検証。PhysicsWorld は形状登録簿としてだけ使う。
namespace zen
{
	namespace
	{
		constexpr float kTol{ 1.0e-3f };
		const Vector3f kDown{ 0.0f, -1.0f, 0.0f };
		const Vector3f kOne{ 1.0f, 1.0f, 1.0f };

		[[nodiscard]] PhysicsShapeId MakeBox(PhysicsWorld& store, const Vector3f& halfExtents)
		{
			PhysicsShapeDesc desc{};
			desc.type = PhysicsShapeType::Box;
			desc.halfExtents = halfExtents;
			return store.CreateShape(desc);
		}
	}

	TEST(PhysicsQuerySceneTest, RayHitsBoxTopWithNormalAndUserId)
	{
		PhysicsWorld store{};
		PhysicsQueryScene scene{ store };
		const PhysicsShapeId box{ MakeBox(store, Vector3f{ 5.0f, 1.0f, 5.0f }) };
		ASSERT_TRUE(box.IsValid());
		const PhysicsQueryInstanceId id{ scene.Add(box, Vector3f{ 0.0f, 0.0f, 0.0f }, Quaternion::Identity, kOne, 42u) };
		ASSERT_TRUE(id.IsValid());
		EXPECT_EQ(scene.InstanceCount(), 1u);

		PhysicsQueryHit hit{};
		ASSERT_TRUE(scene.CastRay(Vector3f{ 0.5f, 10.0f, -0.5f }, kDown, 100.0f, PhysicsQueryFilter{}, hit));
		EXPECT_NEAR(hit.position.GetY(), 1.0f, kTol);   // 上面 y = +1
		EXPECT_NEAR(hit.normal.GetY(), 1.0f, kTol);
		EXPECT_NEAR(hit.fraction, 9.0f / 100.0f, kTol);
		EXPECT_EQ(hit.userId, 42u);
		EXPECT_EQ(hit.instance, id);

		// 届かない距離は当たらない。
		EXPECT_FALSE(scene.CastRay(Vector3f{ 0.0f, 10.0f, 0.0f }, kDown, 5.0f, PhysicsQueryFilter{}, hit));
		// 箱の内側から始まるレイは捕まらない(凸を面として扱う。壁にめり込んだ点からの床探しが壁で止まらない)。
		EXPECT_FALSE(scene.CastRay(Vector3f{ 0.0f, 0.0f, 0.0f }, kDown, 100.0f, PhysicsQueryFilter{}, hit));
		// 箱の外(XZ)は当たらない。
		EXPECT_FALSE(scene.CastRay(Vector3f{ 20.0f, 10.0f, 0.0f }, kDown, 100.0f, PhysicsQueryFilter{}, hit));
	}

	TEST(PhysicsQuerySceneTest, ClosestOfManyAndFilters)
	{
		PhysicsWorld store{};
		PhysicsQueryScene scene{ store };
		const PhysicsShapeId slab{ MakeBox(store, Vector3f{ 5.0f, 0.5f, 5.0f }) };
		// 床(上面 0)と、その上の台(上面 3)。レイヤ: 床 = 1、台 = 2。
		const PhysicsQueryInstanceId floorId{ scene.Add(slab, Vector3f{ 0.0f, -0.5f, 0.0f }, Quaternion::Identity, kOne, 1u, 1u) };
		const PhysicsQueryInstanceId deskId{ scene.Add(slab, Vector3f{ 0.0f, 2.5f, 0.0f }, Quaternion::Identity, kOne, 2u, 2u) };
		ASSERT_TRUE(floorId.IsValid() && deskId.IsValid());

		PhysicsQueryHit hit{};
		ASSERT_TRUE(scene.CastRay(Vector3f{ 0.0f, 10.0f, 0.0f }, kDown, 100.0f, PhysicsQueryFilter{}, hit));
		EXPECT_EQ(hit.userId, 2u); // 最近傍 = 台
		EXPECT_NEAR(hit.position.GetY(), 3.0f, kTol);

		// userId 除外 → 床に届く。
		const uint64_t excluded[]{ 2u };
		PhysicsQueryFilter filter{};
		filter.excludeUserIds = Span<const uint64_t>{ excluded, 1 };
		ASSERT_TRUE(scene.CastRay(Vector3f{ 0.0f, 10.0f, 0.0f }, kDown, 100.0f, filter, hit));
		EXPECT_EQ(hit.userId, 1u);
		EXPECT_NEAR(hit.position.GetY(), 0.0f, kTol);

		// レイヤマスク(床のみ)→ 床。
		PhysicsQueryFilter layerFilter{};
		layerFilter.layerMask = 1u;
		ASSERT_TRUE(scene.CastRay(Vector3f{ 0.0f, 10.0f, 0.0f }, kDown, 100.0f, layerFilter, hit));
		EXPECT_EQ(hit.userId, 1u);

		// 台のレイヤを変えると床のみのマスクでも台に当たる。
		ASSERT_TRUE(scene.SetLayers(deskId, 1u));
		ASSERT_TRUE(scene.CastRay(Vector3f{ 0.0f, 10.0f, 0.0f }, kDown, 100.0f, layerFilter, hit));
		EXPECT_EQ(hit.userId, 2u);

		// 台を動かす → 新しい高さに当たる。除去 → 床。
		ASSERT_TRUE(scene.SetTransform(deskId, Vector3f{ 0.0f, 5.5f, 0.0f }, Quaternion::Identity, kOne));
		ASSERT_TRUE(scene.CastRay(Vector3f{ 0.0f, 10.0f, 0.0f }, kDown, 100.0f, PhysicsQueryFilter{}, hit));
		EXPECT_NEAR(hit.position.GetY(), 6.0f, kTol);
		scene.Remove(deskId);
		EXPECT_EQ(scene.InstanceCount(), 1u);
		ASSERT_TRUE(scene.CastRay(Vector3f{ 0.0f, 10.0f, 0.0f }, kDown, 100.0f, PhysicsQueryFilter{}, hit));
		EXPECT_EQ(hit.userId, 1u);
		EXPECT_FALSE(scene.SetTransform(deskId, Vector3f{}, Quaternion::Identity, kOne)); // 無効 id
	}

	TEST(PhysicsQuerySceneTest, InstanceScaleAndRotationApply)
	{
		PhysicsWorld store{};
		PhysicsQueryScene scene{ store };
		const PhysicsShapeId unit{ MakeBox(store, Vector3f{ 1.0f, 1.0f, 1.0f }) };
		// スケール y=3 → 上面 y = 3。
		const PhysicsQueryInstanceId id{ scene.Add(unit, Vector3f{ 0.0f, 0.0f, 0.0f }, Quaternion::Identity,
			Vector3f{ 1.0f, 3.0f, 1.0f }, 7u) };
		ASSERT_TRUE(id.IsValid());
		PhysicsQueryHit hit{};
		ASSERT_TRUE(scene.CastRay(Vector3f{ 0.0f, 10.0f, 0.0f }, kDown, 100.0f, PhysicsQueryFilter{}, hit));
		EXPECT_NEAR(hit.position.GetY(), 3.0f, kTol);

		// 90 度回して x 方向に伸ばす: 半辺 (1,3,1) を y 軸回りに回しても上面は 3 のまま、x 方向は ±1 のまま。
		// 代わりに x 軸回りに 90 度 → 上面 = 1、z 方向が ±3。
		const float half{ 3.14159265f * 0.5f };
		const Quaternion aroundX{ std::sin(half * 0.5f), 0.0f, 0.0f, std::cos(half * 0.5f) };
		ASSERT_TRUE(scene.SetTransform(id, Vector3f{ 0.0f, 0.0f, 0.0f }, aroundX, Vector3f{ 1.0f, 3.0f, 1.0f }));
		ASSERT_TRUE(scene.CastRay(Vector3f{ 0.0f, 10.0f, 2.5f }, kDown, 100.0f, PhysicsQueryFilter{}, hit));
		EXPECT_NEAR(hit.position.GetY(), 1.0f, kTol);
		EXPECT_FALSE(scene.CastRay(Vector3f{ 0.0f, 10.0f, 3.5f }, kDown, 100.0f, PhysicsQueryFilter{}, hit));
	}

	TEST(PhysicsQuerySceneTest, HeightFieldAndMeshAreQueryable)
	{
		PhysicsWorld store{};
		PhysicsQueryScene scene{ store };

		// 高さ場: 5x5 サンプル((n-1) はブロックサイズ 2 の倍数)、全て高さ 2、間隔 1 → (0..4, 2, 0..4) の平面。
		std::vector<float> heights(25, 2.0f);
		PhysicsShapeDesc hf{};
		hf.type = PhysicsShapeType::HeightField;
		hf.heightSamples = heights.data();
		hf.heightSampleCount = 5;
		hf.heightOffset = Vector3f{ 0.0f, 0.0f, 0.0f };
		hf.heightScale = Vector3f{ 1.0f, 1.0f, 1.0f };
		const PhysicsShapeId field{ store.CreateShape(hf) };
		ASSERT_TRUE(field.IsValid());
		ASSERT_TRUE(scene.Add(field, Vector3f{ 10.0f, 0.0f, 0.0f }, Quaternion::Identity, kOne, 1u).IsValid());
		PhysicsQueryHit hit{};
		ASSERT_TRUE(scene.CastRay(Vector3f{ 11.5f, 10.0f, 1.5f }, kDown, 100.0f, PhysicsQueryFilter{}, hit));
		EXPECT_NEAR(hit.position.GetY(), 2.0f, kTol);
		EXPECT_NEAR(hit.normal.GetY(), 1.0f, kTol);

		// トライメッシュ: y=5 の正方形(±2)。裏面は無視されるので、上から当たる巻き方を採る。
		const Vector3f quad[4]{
			Vector3f{ -2.0f, 5.0f, -2.0f }, Vector3f{ 2.0f, 5.0f, -2.0f },
			Vector3f{ 2.0f, 5.0f, 2.0f }, Vector3f{ -2.0f, 5.0f, 2.0f } };
		const uint32_t windings[2][6]{ { 0, 1, 2, 0, 2, 3 }, { 0, 2, 1, 0, 3, 2 } };
		bool hitFromAbove{ false };
		for (const auto& indices : windings)
		{
			PhysicsShapeDesc mesh{};
			mesh.type = PhysicsShapeType::Mesh;
			mesh.points = quad;
			mesh.pointCount = 4;
			mesh.indices = indices;
			mesh.indexCount = 6;
			const PhysicsShapeId shape{ store.CreateShape(mesh) };
			ASSERT_TRUE(shape.IsValid());
			PhysicsQueryScene meshScene{ store };
			ASSERT_TRUE(meshScene.Add(shape, Vector3f{ 0.0f, 0.0f, 0.0f }, Quaternion::Identity, kOne, 9u).IsValid());
			if (meshScene.CastRay(Vector3f{ 0.5f, 10.0f, 0.5f }, kDown, 100.0f, PhysicsQueryFilter{}, hit))
			{
				EXPECT_NEAR(hit.position.GetY(), 5.0f, kTol);
				EXPECT_GT(hit.normal.GetY(), 0.5f);
				hitFromAbove = true;
				// 同じメッシュを下から(裏面)は無視される。
				EXPECT_FALSE(meshScene.CastRay(Vector3f{ 0.5f, 0.0f, 0.5f }, Vector3f{ 0.0f, 1.0f, 0.0f }, 100.0f,
					PhysicsQueryFilter{}, hit));
			}
		}
		EXPECT_TRUE(hitFromAbove);
	}

	TEST(PhysicsQuerySceneTest, BoxSweepStopsOnContact)
	{
		PhysicsWorld store{};
		PhysicsQueryScene scene{ store };
		const PhysicsShapeId floor{ MakeBox(store, Vector3f{ 5.0f, 0.5f, 5.0f }) };
		ASSERT_TRUE(scene.Add(floor, Vector3f{ 0.0f, -0.5f, 0.0f }, Quaternion::Identity, kOne, 1u).IsValid());

		// 半辺 0.5 の箱を y=5 から 10 だけ下へ: 底面が床上面(0)に着く移動量 = 4.5 → fraction 0.45。
		PhysicsQueryHit hit{};
		ASSERT_TRUE(scene.CastBox(Vector3f{ 0.5f, 0.5f, 0.5f }, Vector3f{ 0.0f, 5.0f, 0.0f }, Quaternion::Identity,
			kDown, 10.0f, PhysicsQueryFilter{}, hit));
		EXPECT_NEAR(hit.fraction, 0.45f, 1.0e-2f);
		EXPECT_NEAR(hit.position.GetY(), 0.0f, 1.0e-2f);
		EXPECT_GT(hit.normal.GetY(), 0.9f);
		EXPECT_EQ(hit.userId, 1u);

		// 床の外側を落としても当たらない。
		EXPECT_FALSE(scene.CastBox(Vector3f{ 0.5f, 0.5f, 0.5f }, Vector3f{ 20.0f, 5.0f, 0.0f }, Quaternion::Identity,
			kDown, 10.0f, PhysicsQueryFilter{}, hit));
	}
}
