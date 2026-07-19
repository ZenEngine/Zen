#include <ZnPhysics/PhysicsWorld.h>
#include <gtest/gtest.h>
#include <cmath>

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
