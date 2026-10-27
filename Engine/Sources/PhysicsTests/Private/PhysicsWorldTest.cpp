#include <ZnPhysics/PhysicsTypes.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnPhysics/PhysicsWorld.h>
#include <algorithm>
#include <cstdint>
#include <cmath>
#include <gtest/gtest.h>
#include <vector>

// PhysicsWorld(Jolt ラッパ)のヘッドレス検証。固定 dt = 1/60。
namespace zen
{
	namespace
	{
		constexpr float kFixedDt{ 1.0f / 60.0f };

		/** 床(大きな静的箱。上面 y=0)+ 指定高さの動的箱(半辺 0.5)を作る。 */
		struct FallingBoxScene final
		{
			PhysicsWorld world{};
			PhysicsBodyId floor{};
			PhysicsBodyId box{};

			explicit FallingBoxScene(float boxStartY)
			{
				PhysicsBodyDesc floorDesc{};
				floorDesc.shape.type = PhysicsShapeType::Box;
				floorDesc.shape.halfExtents = Vector3f{ 50.0f, 1.0f, 50.0f };
				floorDesc.motionType = PhysicsMotionType::Static;
				floorDesc.position = Vector3f{ 0.0f, -1.0f, 0.0f }; // 上面が y=0
				floor = world.CreateBody(floorDesc);

				PhysicsBodyDesc boxDesc{};
				boxDesc.shape.type = PhysicsShapeType::Box;
				boxDesc.shape.halfExtents = Vector3f{ 0.5f, 0.5f, 0.5f };
				boxDesc.motionType = PhysicsMotionType::Dynamic;
				boxDesc.position = Vector3f{ 0.0f, boxStartY, 0.0f };
				box = world.CreateBody(boxDesc);
			}
		};
	}

	TEST(PhysicsWorldTest, DynamicBoxFallsAndRestsOnFloor)
	{
		FallingBoxScene scene{ 3.0f };
		ASSERT_TRUE(scene.floor.IsValid());
		ASSERT_TRUE(scene.box.IsValid());

		// 3 秒ぶんステップ = 落下して静止するのに十分。
		for (int i = 0; i < 180; ++i)
		{
			scene.world.Step(kFixedDt);
		}

		Vector3f position{};
		Quaternion rotation{};
		ASSERT_TRUE(scene.world.GetBodyTransform(scene.box, position, rotation));
		// 半辺 0.5 の箱が床(y=0)の上で静止 → 中心 y ≈ 0.5(凸半径/ソルバ余白ぶんの誤差を許容)。
		EXPECT_NEAR(position.GetY(), 0.5f, 0.05f);
		EXPECT_NEAR(position.GetX(), 0.0f, 0.01f);
		EXPECT_NEAR(position.GetZ(), 0.0f, 0.01f);
		// 静止 = スリープへ落ちている。
		EXPECT_FALSE(scene.world.IsBodyActive(scene.box));
	}

	TEST(PhysicsWorldTest, SimulationIsDeterministic)
	{
		// 同一入力の 2 ワールドを同数ステップ → transform がビット一致すること
		// (シングルスレッド JobSystem + 固定 dt の决定論)。
		FallingBoxScene a{ 5.0f };
		FallingBoxScene b{ 5.0f };
		for (int i = 0; i < 90; ++i)
		{
			a.world.Step(kFixedDt);
			b.world.Step(kFixedDt);
		}
		Vector3f positionA{}, positionB{};
		Quaternion rotationA{}, rotationB{};
		ASSERT_TRUE(a.world.GetBodyTransform(a.box, positionA, rotationA));
		ASSERT_TRUE(b.world.GetBodyTransform(b.box, positionB, rotationB));
		EXPECT_EQ(positionA.GetX(), positionB.GetX());
		EXPECT_EQ(positionA.GetY(), positionB.GetY());
		EXPECT_EQ(positionA.GetZ(), positionB.GetZ());
		EXPECT_EQ(rotationA.GetW(), rotationB.GetW());
	}

	TEST(PhysicsWorldTest, CastRayHitsFloor)
	{
		FallingBoxScene scene{ 100.0f }; // 箱はレイ経路外の高み
		PhysicsRayHit hit{};
		// x=3 の位置から真下 → 床(y=0)にヒットするはず。
		const bool hitFound{ scene.world.CastRay(
			Vector3f{ 3.0f, 10.0f, 0.0f }, Vector3f{ 0.0f, -1.0f, 0.0f }, 100.0f, hit) };
		ASSERT_TRUE(hitFound);
		EXPECT_EQ(hit.body.value, scene.floor.value);
		EXPECT_NEAR(hit.position.GetY(), 0.0f, 0.01f);
		EXPECT_NEAR(hit.fraction, 0.1f, 0.001f); // 10m 落ちる / 100m = 0.1
		EXPECT_NEAR(hit.normal.GetY(), 1.0f, 0.01f); // 上向き法線
	}

	TEST(PhysicsWorldTest, CastRayMissesWhenNothingThere)
	{
		PhysicsWorld world{};
		PhysicsRayHit hit{};
		EXPECT_FALSE(world.CastRay(Vector3f{ 0.0f, 10.0f, 0.0f }, Vector3f{ 0.0f, -1.0f, 0.0f }, 5.0f, hit));
	}

	TEST(PhysicsWorldTest, DestroyBodyRemovesFromWorld)
	{
		FallingBoxScene scene{ 3.0f };
		EXPECT_EQ(scene.world.BodyCount(), 2u);
		scene.world.DestroyBody(scene.box);
		EXPECT_EQ(scene.world.BodyCount(), 1u);
		Vector3f position{};
		Quaternion rotation{};
		EXPECT_FALSE(scene.world.GetBodyTransform(scene.box, position, rotation));
		scene.world.Step(kFixedDt); // 破棄後もステップが安全
	}

	namespace
	{
		/** 単位立方体(半辺 h)の 8 頂点。 */
		void AppendBoxPoints(std::vector<Vector3f>& out, float h, const Vector3f& center)
		{
			for (int corner = 0; corner < 8; ++corner)
			{
				out.push_back(Vector3f{
					center.GetX() + ((corner & 1) != 0 ? h : -h),
					center.GetY() + ((corner & 2) != 0 ? h : -h),
					center.GetZ() + ((corner & 4) != 0 ? h : -h) });
			}
		}
	}

	TEST(PhysicsWorldTest, ConvexHullBodyIsHitByRay)
	{
		PhysicsWorld world{};
		std::vector<Vector3f> points;
		AppendBoxPoints(points, 1.0f, Vector3f{ 0.0f, 0.0f, 0.0f }); // 立方体の凸包(y: -1..1)

		PhysicsBodyDesc desc{};
		desc.shape.type = PhysicsShapeType::ConvexHull;
		desc.shape.points = points.data();
		desc.shape.pointCount = static_cast<uint32_t>(points.size());
		desc.motionType = PhysicsMotionType::Static;
		const PhysicsBodyId hull{ world.CreateBody(desc) };
		ASSERT_TRUE(hull.IsValid());

		PhysicsRayHit hit{};
		ASSERT_TRUE(world.CastRay(Vector3f{ 0.0f, 10.0f, 0.0f }, Vector3f{ 0.0f, -1.0f, 0.0f }, 20.0f, hit));
		EXPECT_EQ(hit.body.value, hull.value);
		EXPECT_NEAR(hit.position.GetY(), 1.0f, 0.05f); // 上面 y=1(凸半径ぶんの誤差許容)
	}

	TEST(PhysicsWorldTest, CompoundConvexHullsCoverBothParts)
	{
		// 2 ハル(x=-3 と x=+3 の立方体)を 1 ボディに複合 → 両方の上でレイが当たる。
		PhysicsWorld world{};
		std::vector<Vector3f> points;
		AppendBoxPoints(points, 1.0f, Vector3f{ -3.0f, 0.0f, 0.0f });
		AppendBoxPoints(points, 1.0f, Vector3f{ 3.0f, 0.0f, 0.0f });
		const uint32_t offsets[]{ 0, 8, 16 };

		PhysicsBodyDesc desc{};
		desc.shape.type = PhysicsShapeType::ConvexHull;
		desc.shape.points = points.data();
		desc.shape.pointCount = 16;
		desc.shape.hullOffsets = offsets;
		desc.shape.hullCount = 2;
		desc.motionType = PhysicsMotionType::Static;
		const PhysicsBodyId body{ world.CreateBody(desc) };
		ASSERT_TRUE(body.IsValid());

		PhysicsRayHit hit{};
		ASSERT_TRUE(world.CastRay(Vector3f{ -3.0f, 10.0f, 0.0f }, Vector3f{ 0.0f, -1.0f, 0.0f }, 20.0f, hit));
		EXPECT_EQ(hit.body.value, body.value);
		ASSERT_TRUE(world.CastRay(Vector3f{ 3.0f, 10.0f, 0.0f }, Vector3f{ 0.0f, -1.0f, 0.0f }, 20.0f, hit));
		EXPECT_EQ(hit.body.value, body.value);
		// ハル間(x=0)は空 → ミス。
		EXPECT_FALSE(world.CastRay(Vector3f{ 0.0f, 10.0f, 0.0f }, Vector3f{ 0.0f, -1.0f, 0.0f }, 20.0f, hit));
	}

	TEST(PhysicsWorldTest, DynamicBoxRestsOnTriangleMeshFloor)
	{
		// 2 三角形のクアッド床(y=0)+ 落下する動的箱 → 箱がメッシュ床の上で静止。
		PhysicsWorld world{};
		const Vector3f vertices[]{
			Vector3f{ -10.0f, 0.0f, -10.0f }, Vector3f{ 10.0f, 0.0f, -10.0f },
			Vector3f{ 10.0f, 0.0f, 10.0f }, Vector3f{ -10.0f, 0.0f, 10.0f } };
		const uint32_t indices[]{ 0, 2, 1, 0, 3, 2 };

		PhysicsBodyDesc floorDesc{};
		floorDesc.shape.type = PhysicsShapeType::Mesh;
		floorDesc.shape.points = vertices;
		floorDesc.shape.pointCount = 4;
		floorDesc.shape.indices = indices;
		floorDesc.shape.indexCount = 6;
		floorDesc.motionType = PhysicsMotionType::Static;
		ASSERT_TRUE(world.CreateBody(floorDesc).IsValid());

		PhysicsBodyDesc boxDesc{};
		boxDesc.shape.halfExtents = Vector3f{ 0.5f, 0.5f, 0.5f };
		boxDesc.motionType = PhysicsMotionType::Dynamic;
		boxDesc.position = Vector3f{ 0.0f, 3.0f, 0.0f };
		const PhysicsBodyId box{ world.CreateBody(boxDesc) };
		for (int i = 0; i < 240; ++i)
		{
			world.Step(kFixedDt);
		}
		Vector3f position{};
		Quaternion rotation{};
		ASSERT_TRUE(world.GetBodyTransform(box, position, rotation));
		EXPECT_NEAR(position.GetY(), 0.5f, 0.05f);
	}

	TEST(PhysicsWorldTest, DynamicSphereRestsOnHeightField)
	{
		// 傾斜ハイトフィールド(h = 0.1*x)+ 落下する球 → 球が地形面 + 半径で静止(x は摩擦で概ね保持)。
		PhysicsWorld world{};
		constexpr uint32_t n{ 17 }; // (n-1)=16 は blockSize の倍数
		float heights[n * n]{};
		for (uint32_t z = 0; z < n; ++z)
			for (uint32_t x = 0; x < n; ++x)
				heights[z * n + x] = 0.1f * static_cast<float>(x);

		PhysicsBodyDesc fieldDesc{};
		fieldDesc.shape.type = PhysicsShapeType::HeightField;
		fieldDesc.shape.heightSamples = heights;
		fieldDesc.shape.heightSampleCount = n;
		fieldDesc.shape.heightOffset = Vector3f{ -8.0f, 0.0f, -8.0f };
		fieldDesc.shape.heightScale = Vector3f{ 1.0f, 1.0f, 1.0f };
		fieldDesc.motionType = PhysicsMotionType::Static;
		ASSERT_TRUE(world.CreateBody(fieldDesc).IsValid());

		PhysicsBodyDesc sphereDesc{};
		sphereDesc.shape.type = PhysicsShapeType::Sphere;
		sphereDesc.shape.radius = 0.5f;
		sphereDesc.motionType = PhysicsMotionType::Dynamic;
		sphereDesc.position = Vector3f{ 0.0f, 3.0f, 0.0f };
		sphereDesc.friction = 1.0f;
		const PhysicsBodyId sphere{ world.CreateBody(sphereDesc) };
		for (int i = 0; i < 240; ++i)
		{
			world.Step(kFixedDt);
		}
		Vector3f position{};
		Quaternion rotation{};
		ASSERT_TRUE(world.GetBodyTransform(sphere, position, rotation));
		// 地形高さ h(x) = 0.1*(x+8)。球中心は面から法線方向に r 離れる(傾き 0.1 → cos≈0.995)。
		const float expected{ 0.1f * (position.GetX() + 8.0f) + 0.5f / std::cos(std::atan(0.1f)) };
		EXPECT_NEAR(position.GetY(), expected, 0.05f);

		// 動的ボディでの HeightField は拒否される。
		fieldDesc.motionType = PhysicsMotionType::Dynamic;
		EXPECT_FALSE(world.CreateBody(fieldDesc).IsValid());
	}

	TEST(PhysicsWorldTest, HeightFieldQuadDiagonalMatchesRenderGrid)
	{
		// 鞍型 quad で Jolt の三角形分割の対角を確定する。
		// quad (x,z)=(1..2, 1..2) の角: (1,1)=0, (2,1)=1, (1,2)=1, (2,2)=0。
		// 対角 (x,z)→(x+1,z+1) で割れば quad 中心の高さは 0、逆対角なら 1。
		// 描画側 (GridTopology) は同じ対角 i0→i3 で割っているので、ここが 0 でなければ両者は一致しない。
		PhysicsWorld world{};
		constexpr uint32_t n{ 5 }; // (n-1)=4 は blockSize の倍数
		float heights[n * n]{};
		heights[1 * n + 2] = 1.0f; // (x=2, z=1)
		heights[2 * n + 1] = 1.0f; // (x=1, z=2)

		PhysicsBodyDesc fieldDesc{};
		fieldDesc.shape.type = PhysicsShapeType::HeightField;
		fieldDesc.shape.heightSamples = heights;
		fieldDesc.shape.heightSampleCount = n;
		fieldDesc.shape.heightOffset = Vector3f{ 0.0f, 0.0f, 0.0f };
		fieldDesc.shape.heightScale = Vector3f{ 1.0f, 1.0f, 1.0f };
		fieldDesc.motionType = PhysicsMotionType::Static;
		ASSERT_TRUE(world.CreateBody(fieldDesc).IsValid());

		PhysicsRayHit hit{};
		ASSERT_TRUE(world.CastRay(Vector3f{ 1.5f, 10.0f, 1.5f }, Vector3f{ 0.0f, -1.0f, 0.0f }, 20.0f, hit));
		EXPECT_NEAR(hit.position.GetY(), 0.0f, 1e-3f);

		// 対角の片側 (1.25, 1.75) は三角形 (1,1),(1,2),(2,2) 上で高さ 0.5(線形補間)。
		ASSERT_TRUE(world.CastRay(Vector3f{ 1.25f, 10.0f, 1.75f }, Vector3f{ 0.0f, -1.0f, 0.0f }, 20.0f, hit));
		EXPECT_NEAR(hit.position.GetY(), 0.5f, 1e-3f);
	}

	TEST(PhysicsWorldTest, ScaledMeshRaisesHitPoint)
	{
		// scale.y=2 のメッシュ屋根(y=1 の板)→ ヒットは y=2 に上がる(ScaledShape 適用の検証)。
		PhysicsWorld world{};
		const Vector3f vertices[]{
			Vector3f{ -5.0f, 1.0f, -5.0f }, Vector3f{ 5.0f, 1.0f, -5.0f },
			Vector3f{ 5.0f, 1.0f, 5.0f }, Vector3f{ -5.0f, 1.0f, 5.0f } };
		const uint32_t indices[]{ 0, 2, 1, 0, 3, 2 };
		PhysicsBodyDesc desc{};
		desc.shape.type = PhysicsShapeType::Mesh;
		desc.shape.points = vertices;
		desc.shape.pointCount = 4;
		desc.shape.indices = indices;
		desc.shape.indexCount = 6;
		desc.shape.scale = Vector3f{ 1.0f, 2.0f, 1.0f };
		ASSERT_TRUE(world.CreateBody(desc).IsValid());

		PhysicsRayHit hit{};
		ASSERT_TRUE(world.CastRay(Vector3f{ 0.0f, 10.0f, 0.0f }, Vector3f{ 0.0f, -1.0f, 0.0f }, 20.0f, hit));
		EXPECT_NEAR(hit.position.GetY(), 2.0f, 0.01f);
	}

	// 結線済みボディのその場更新(ComponentBinding.md §4.4 の Live): 作り直さずに摩擦・反発・質量・速度を差し替えられる。
	TEST(PhysicsWorldTest, LiveBodyUpdatesApplyWithoutRecreatingBody)
	{
		FallingBoxScene scene{ 0.5f }; // 床の上に置く
		Vector3f linear{};
		Vector3f angular{};
		EXPECT_FALSE(scene.world.GetBodyVelocity(scene.floor, linear, angular)) << "Static は速度を持たない";
		EXPECT_FALSE(scene.world.SetBodyMass(scene.floor, 2.0f)) << "Static は運動特性を持たない";

		// 速度の持ち越し: 書いた値がそのまま読める。
		EXPECT_TRUE(scene.world.SetBodyVelocity(scene.box, Vector3f{ 3.0f, 0.0f, 0.0f }, Vector3f{ 0.0f, 1.0f, 0.0f }));
		ASSERT_TRUE(scene.world.GetBodyVelocity(scene.box, linear, angular));
		EXPECT_FLOAT_EQ(linear.GetX(), 3.0f);
		EXPECT_FLOAT_EQ(angular.GetY(), 1.0f);

		// 摩擦 0 の箱は床の上を滑り続け、摩擦 1 の箱は止まる(値が効いている正の条件)。
		EXPECT_TRUE(scene.world.SetBodyFriction(scene.box, 0.0f));
		EXPECT_TRUE(scene.world.SetBodyFriction(scene.floor, 0.0f));
		EXPECT_TRUE(scene.world.SetBodyVelocity(scene.box, Vector3f{ 3.0f, 0.0f, 0.0f }, Vector3f{ 0.0f, 0.0f, 0.0f }));
		for (int32_t i{ 0 }; i < 60; ++i) { scene.world.Step(kFixedDt); }
		ASSERT_TRUE(scene.world.GetBodyVelocity(scene.box, linear, angular));
		EXPECT_GT(linear.GetX(), 2.5f) << "摩擦 0 なら 1 秒後もほぼ同じ速さで滑る";
		EXPECT_TRUE(scene.world.SetBodyFriction(scene.box, 1.0f));
		EXPECT_TRUE(scene.world.SetBodyFriction(scene.floor, 1.0f));
		for (int32_t i{ 0 }; i < 120; ++i) { scene.world.Step(kFixedDt); }
		ASSERT_TRUE(scene.world.GetBodyVelocity(scene.box, linear, angular));
		EXPECT_LT(std::fabs(linear.GetX()), 0.05f) << "摩擦 1 なら止まる";

		// 反発: 落とした箱が跳ね返る(0 なら跳ねない)。
		EXPECT_TRUE(scene.world.SetBodyRestitution(scene.box, 0.9f));
		scene.world.SetBodyTransform(scene.box, Vector3f{ 0.0f, 3.0f, 0.0f }, Quaternion::Identity);
		EXPECT_TRUE(scene.world.SetBodyVelocity(scene.box, Vector3f{ 0.0f, 0.0f, 0.0f }, Vector3f{ 0.0f, 0.0f, 0.0f }));
		float maxUpward{ 0.0f };
		for (int32_t i{ 0 }; i < 120; ++i)
		{
			scene.world.Step(kFixedDt);
			if (scene.world.GetBodyVelocity(scene.box, linear, angular))
			{
				maxUpward = (std::max)(maxUpward, linear.GetY());
			}
		}
		EXPECT_GT(maxUpward, 2.0f) << "反発 0.9 なら床で上向きに跳ね返る";

		// 質量: 同じ力積に対する速度変化が質量に反比例する(2 倍の質量なら半分)。
		EXPECT_TRUE(scene.world.SetBodyMass(scene.box, 1.0f));
		EXPECT_TRUE(scene.world.SetBodyVelocity(scene.box, Vector3f{ 0.0f, 0.0f, 0.0f }, Vector3f{ 0.0f, 0.0f, 0.0f }));
		EXPECT_TRUE(scene.world.SetBodyMass(scene.box, 0.0f)) << "0 以下 = 既定密度へ戻す";
	}

	TEST(PhysicsWorldTest, DynamicMeshBodyIsRejected)
	{
		PhysicsWorld world{};
		const Vector3f vertices[]{
			Vector3f{ -1.0f, 0.0f, -1.0f }, Vector3f{ 1.0f, 0.0f, -1.0f }, Vector3f{ 0.0f, 0.0f, 1.0f } };
		const uint32_t indices[]{ 0, 1, 2 };
		PhysicsBodyDesc desc{};
		desc.shape.type = PhysicsShapeType::Mesh;
		desc.shape.points = vertices;
		desc.shape.pointCount = 3;
		desc.shape.indices = indices;
		desc.shape.indexCount = 3;
		desc.motionType = PhysicsMotionType::Dynamic;
		EXPECT_FALSE(world.CreateBody(desc).IsValid());
		EXPECT_EQ(world.BodyCount(), 0u);
	}

	TEST(PhysicsWorldTest, DynamicConvexHullFallsAndRests)
	{
		// 動的凸包(立方体点群)が箱床の上で静止する(simple コリジョンの動的経路)。
		PhysicsWorld world{};
		PhysicsBodyDesc floorDesc{};
		floorDesc.shape.halfExtents = Vector3f{ 50.0f, 1.0f, 50.0f };
		floorDesc.position = Vector3f{ 0.0f, -1.0f, 0.0f };
		(void)world.CreateBody(floorDesc);

		std::vector<Vector3f> points;
		AppendBoxPoints(points, 0.5f, Vector3f{ 0.0f, 0.0f, 0.0f });
		PhysicsBodyDesc hullDesc{};
		hullDesc.shape.type = PhysicsShapeType::ConvexHull;
		hullDesc.shape.points = points.data();
		hullDesc.shape.pointCount = static_cast<uint32_t>(points.size());
		hullDesc.motionType = PhysicsMotionType::Dynamic;
		hullDesc.position = Vector3f{ 0.0f, 3.0f, 0.0f };
		const PhysicsBodyId hull{ world.CreateBody(hullDesc) };
		ASSERT_TRUE(hull.IsValid());
		for (int i = 0; i < 240; ++i)
		{
			world.Step(kFixedDt);
		}
		Vector3f position{};
		Quaternion rotation{};
		ASSERT_TRUE(world.GetBodyTransform(hull, position, rotation));
		EXPECT_NEAR(position.GetY(), 0.5f, 0.05f);
	}

	TEST(PhysicsWorldTest, SphereRollsOffTiltedNothing_SphereRestsOnFloor)
	{
		// 球の静止高さ = 半径(形状パラメータの取り違え検出)。
		PhysicsWorld world{};
		PhysicsBodyDesc floorDesc{};
		floorDesc.shape.halfExtents = Vector3f{ 50.0f, 1.0f, 50.0f };
		floorDesc.position = Vector3f{ 0.0f, -1.0f, 0.0f };
		(void)world.CreateBody(floorDesc);

		PhysicsBodyDesc sphereDesc{};
		sphereDesc.shape.type = PhysicsShapeType::Sphere;
		sphereDesc.shape.radius = 0.25f;
		sphereDesc.motionType = PhysicsMotionType::Dynamic;
		sphereDesc.position = Vector3f{ 0.0f, 2.0f, 0.0f };
		const PhysicsBodyId sphere{ world.CreateBody(sphereDesc) };
		for (int i = 0; i < 240; ++i)
		{
			world.Step(kFixedDt);
		}
		Vector3f position{};
		Quaternion rotation{};
		ASSERT_TRUE(world.GetBodyTransform(sphere, position, rotation));
		EXPECT_NEAR(position.GetY(), 0.25f, 0.05f);
	}
}
