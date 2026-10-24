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

	// 4 分木(広域判定)の検証: 格子に並べた多数の箱に対し、真下レイ/横レイ/スイープが解析的に決まる相手へ当たること。
	// 姿勢変更(refit)・削除(葉の無効化)・追加(組み直し)・広げすぎ(組み直し閾値)の各経路を通す。
	TEST(PhysicsQuerySceneTest, TreeGridQueriesAndIncrementalUpdates)
	{
		PhysicsWorld store{};
		PhysicsQueryScene scene{ store };
		const PhysicsShapeId unit{ MakeBox(store, Vector3f{ 0.5f, 0.5f, 0.5f }) };
		ASSERT_TRUE(unit.IsValid());

		constexpr uint32_t kSide{ 50 };
		constexpr float kPitch{ 3.0f };
		std::vector<PhysicsQueryInstanceId> ids{};
		ids.reserve(kSide * kSide);
		for (uint32_t x{ 0 }; x < kSide; ++x)
		{
			for (uint32_t z{ 0 }; z < kSide; ++z)
			{
				const Vector3f at{ static_cast<float>(x) * kPitch, 0.0f, static_cast<float>(z) * kPitch };
				ids.push_back(scene.Add(unit, at, Quaternion::Identity, kOne, static_cast<uint64_t>(x) * 100u + z));
				ASSERT_TRUE(ids.back().IsValid());
			}
		}
		EXPECT_EQ(scene.InstanceCount(), kSide * kSide);

		const auto cellId = [](const uint32_t x, const uint32_t z) { return static_cast<uint64_t>(x) * 100u + z; };
		const auto cellIndex = [](const uint32_t x, const uint32_t z) { return x * kSide + z; };

		// 真下レイ: 各セルへ少しずらして落とし、そのセルの上面(y=0.5)に当たる。
		PhysicsQueryHit hit{};
		for (uint32_t x{ 0 }; x < kSide; x += 7)
		{
			for (uint32_t z{ 0 }; z < kSide; z += 5)
			{
				const Vector3f from{ static_cast<float>(x) * kPitch + 0.2f, 10.0f, static_cast<float>(z) * kPitch - 0.3f };
				ASSERT_TRUE(scene.CastRay(from, kDown, 100.0f, PhysicsQueryFilter{}, hit)) << x << "," << z;
				EXPECT_EQ(hit.userId, cellId(x, z));
				EXPECT_NEAR(hit.position.GetY(), 0.5f, kTol);
			}
		}
		// 箱の隙間は当たらない。
		EXPECT_FALSE(scene.CastRay(Vector3f{ 1.5f, 10.0f, 1.5f }, kDown, 100.0f, PhysicsQueryFilter{}, hit));

		// 横レイ: 列 z=10 を x 負側から通すと最初の箱 (0,10) の x=-0.5 面。近い順の枝刈りが最近傍を取りこぼさない。
		ASSERT_TRUE(scene.CastRay(Vector3f{ -20.0f, 0.0f, 30.0f }, Vector3f{ 1.0f, 0.0f, 0.0f }, 500.0f,
			PhysicsQueryFilter{}, hit));
		EXPECT_EQ(hit.userId, cellId(0, 10));
		EXPECT_NEAR(hit.position.GetX(), -0.5f, kTol);
		// 逆向き(x 正側から)は (49,10) の x=147.5 面。
		ASSERT_TRUE(scene.CastRay(Vector3f{ 200.0f, 0.0f, 30.0f }, Vector3f{ -1.0f, 0.0f, 0.0f }, 500.0f,
			PhysicsQueryFilter{}, hit));
		EXPECT_EQ(hit.userId, cellId(49, 10));
		EXPECT_NEAR(hit.position.GetX(), 49.0f * kPitch + 0.5f, kTol);

		// 姿勢変更(refit): (10,10) を y=5 へ上げると、そのセルは y=5.5 で当たる(葉と祖先の AABB が広がる)。
		ASSERT_TRUE(scene.SetTransform(ids[cellIndex(10, 10)], Vector3f{ 30.0f, 5.0f, 30.0f }, Quaternion::Identity, kOne));
		ASSERT_TRUE(scene.CastRay(Vector3f{ 30.1f, 10.0f, 30.1f }, kDown, 100.0f, PhysicsQueryFilter{}, hit));
		EXPECT_EQ(hit.userId, cellId(10, 10));
		EXPECT_NEAR(hit.position.GetY(), 5.5f, kTol);
		// 別のセルへ引っ越し: (11,11) の真上に移すと、そこでは高い方(y=5.5)が先に当たる。
		ASSERT_TRUE(scene.SetTransform(ids[cellIndex(10, 10)], Vector3f{ 33.0f, 5.0f, 33.0f }, Quaternion::Identity, kOne));
		ASSERT_TRUE(scene.CastRay(Vector3f{ 33.1f, 10.0f, 33.1f }, kDown, 100.0f, PhysicsQueryFilter{}, hit));
		EXPECT_EQ(hit.userId, cellId(10, 10));
		EXPECT_NEAR(hit.position.GetY(), 5.5f, kTol);
		// 元の場所には何も無い。
		EXPECT_FALSE(scene.CastRay(Vector3f{ 30.1f, 10.0f, 30.1f }, kDown, 100.0f, PhysicsQueryFilter{}, hit));

		// 削除: (20,20) を消すと当たらない。隣は残る。
		scene.Remove(ids[cellIndex(20, 20)]);
		EXPECT_FALSE(scene.CastRay(Vector3f{ 60.1f, 10.0f, 60.1f }, kDown, 100.0f, PhysicsQueryFilter{}, hit));
		ASSERT_TRUE(scene.CastRay(Vector3f{ 63.1f, 10.0f, 60.1f }, kDown, 100.0f, PhysicsQueryFilter{}, hit));
		EXPECT_EQ(hit.userId, cellId(21, 20));

		// 追加(組み直し): 同じ場所へ新しい箱を置くと再び当たる。
		const PhysicsQueryInstanceId readded{ scene.Add(unit, Vector3f{ 60.0f, 0.0f, 60.0f }, Quaternion::Identity, kOne, 999u) };
		ASSERT_TRUE(readded.IsValid());
		ASSERT_TRUE(scene.CastRay(Vector3f{ 60.1f, 10.0f, 60.1f }, kDown, 100.0f, PhysicsQueryFilter{}, hit));
		EXPECT_EQ(hit.userId, 999u);
		EXPECT_EQ(hit.instance, readded);

		// 広げすぎ → 組み直し: 1 個の箱を生存数より多く動かしても結果は正しい。
		for (uint32_t i{ 0 }; i < kSide * kSide + 10; ++i)
		{
			const float y{ static_cast<float>(i % 3) };
			ASSERT_TRUE(scene.SetTransform(ids[cellIndex(5, 5)], Vector3f{ 15.0f, y, 15.0f }, Quaternion::Identity, kOne));
		}
		ASSERT_TRUE(scene.CastRay(Vector3f{ 15.1f, 10.0f, 15.1f }, kDown, 100.0f, PhysicsQueryFilter{}, hit));
		EXPECT_EQ(hit.userId, cellId(5, 5));
		EXPECT_NEAR(hit.position.GetY(), 0.5f + static_cast<float>((kSide * kSide + 9) % 3), kTol);

		// スイープ: 格子上へ箱を落とすと、そのセルの上面(y=0.5)で止まる。
		ASSERT_TRUE(scene.CastBox(Vector3f{ 0.5f, 0.5f, 0.5f }, Vector3f{ 90.0f, 5.0f, 90.0f }, Quaternion::Identity,
			kDown, 10.0f, PhysicsQueryFilter{}, hit));
		EXPECT_EQ(hit.userId, cellId(30, 30));
		EXPECT_NEAR(hit.fraction, 0.4f, 1.0e-2f);

		// Clear 後は何も当たらず、再追加で復帰する。
		scene.Clear();
		EXPECT_EQ(scene.InstanceCount(), 0u);
		EXPECT_FALSE(scene.CastRay(Vector3f{ 0.1f, 10.0f, 0.1f }, kDown, 100.0f, PhysicsQueryFilter{}, hit));
		ASSERT_TRUE(scene.Add(unit, Vector3f{ 0.0f, 0.0f, 0.0f }, Quaternion::Identity, kOne, 7u).IsValid());
		ASSERT_TRUE(scene.CastRay(Vector3f{ 0.1f, 10.0f, 0.1f }, kDown, 100.0f, PhysicsQueryFilter{}, hit));
		EXPECT_EQ(hit.userId, 7u);
	}
}
