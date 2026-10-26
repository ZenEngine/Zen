#include <ZnCamera/SpringArmComponent.h>
#include <ZnCamera/WorldSpringArmAttachment.h>
#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>
#include <gtest/gtest.h>
#include <cmath>

// SpringArm(Docs/Design/SpringArm.md)のヘッドレス検証:
//  - 子(カメラ Entity)はアームの根元から後方(+Z)へ長さぶん置かれ、アームの向きに従う
//  - TargetOffset(ワールド)/ SocketOffset(アーム空間)
//  - 衝突 probe(球スイープ・Camera チャネル)で遮蔽物の手前へ引き寄せる。probe を無視する Block 以外の相手は通り抜ける
//  - 位置ラグは指数減衰で追従し、最大距離で制限される
//  - InheritYaw = false で親のヨーを継がない
namespace zen
{
	namespace
	{
		constexpr float kTol{ 1.0e-3f };
		constexpr float kDt{ 1.0f / 60.0f };

		struct ArmWorld final
		{
			World world{};
			WorldPhysicsAttachment* physics{ nullptr };
			WorldSpringArmAttachment* arms{ nullptr };
			EntityHandle pivot{};
			EntityHandle camera{};
			SpringArmComponent* arm{ nullptr };

			ArmWorld()
			{
				world.Subsystems().Register<WorldPhysicsAttachment>(nullptr);
				world.Subsystems().Register<WorldSpringArmAttachment>(nullptr);
				(void)world.Subsystems().Initialize();
				physics = &world.Subsystems().GetRequired<WorldPhysicsAttachment>();
				arms = &world.Subsystems().GetRequired<WorldSpringArmAttachment>();

				pivot = world.CreateEntity("Pivot");
				Entity* pivotEntity{ world.GetEntity(pivot) };
				auto* pivotTransform{ new TransformComponent{} };
				pivotTransform->SetLocalTransform(Vector3f{ 0.0f, 1.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
				pivotEntity->AddComponent(pivotTransform);
				arm = new SpringArmComponent{};
				arm->SetTargetArmLength(5.0f);
				pivotEntity->AddComponent(arm);
				world.NotifyEntityReady(pivot);
				GetWorldPhysicsAttachment(world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)

				camera = world.CreateEntity("Camera");
				Entity* cameraEntity{ world.GetEntity(camera) };
				auto* cameraTransform{ new TransformComponent{} };
				cameraTransform->SetLocalTransform(Vector3f{ 0.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
				cameraEntity->AddComponent(cameraTransform);
				world.NotifyEntityReady(camera);
				GetWorldPhysicsAttachment(world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
				(void)world.SetParent(camera, pivot);
			}
			~ArmWorld() { world.Subsystems().Deinitialize(); }

			void SetPivot(const Vector3f& position, const Quaternion& rotation)
			{
				world.GetEntity(pivot)->FindComponentByType<TransformComponent>()->SetLocalTransform(position, rotation, Vector3f{ 1.0f, 1.0f, 1.0f });
			}

			[[nodiscard]] WorldTransform CameraWorld() { return ComputeWorldTransform(world, camera); }

			/** 幅広の静的な壁(チャネル channel・応答 responses)を置く。 */
			void SpawnWall(const Vector3f& center, const Vector3f& halfExtents, uint8_t channel = 0,
				uint64_t responses = PhysicsCollisionProfile::kAllBlock)
			{
				const EntityHandle id{ world.CreateEntity("Wall") };
				Entity* entity{ world.GetEntity(id) };
				auto* transform{ new TransformComponent{} };
				transform->SetLocalTransform(center, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
				entity->AddComponent(transform);
				auto* collider{ new BoxColliderComponent{} };
				collider->SetHalfExtents(halfExtents);
				collider->SetObjectChannel(channel);
				collider->SetCollisionResponses(responses);
				entity->AddComponent(collider);
				world.NotifyEntityReady(id);
				GetWorldPhysicsAttachment(world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
			}
		};

		void ExpectNear(const Vector3f& actual, const Vector3f& expected, const float tol = kTol)
		{
			EXPECT_NEAR(actual.GetX(), expected.GetX(), tol);
			EXPECT_NEAR(actual.GetY(), expected.GetY(), tol);
			EXPECT_NEAR(actual.GetZ(), expected.GetZ(), tol);
		}
	}

	TEST(SpringArmTest, PlacesChildBehindPivotAlongArmRotation)
	{
		ArmWorld w{};
		w.arm->SetDoCollisionTest(false);
		w.arms->Update(kDt);
		EXPECT_EQ(w.arms->ArmCount(), 1u);
		// 根元 (0,1,0)・向き identity → 後方 = +Z へ 5m。
		ExpectNear(w.CameraWorld().translation, Vector3f{ 0.0f, 1.0f, 5.0f });

		// ヨー 90°(Y 軸)→ 後方が回る。向きも子に写る。
		const Quaternion yaw{ Quaternion::FromRotationY(3.14159265f * 0.5f) };
		w.SetPivot(Vector3f{ 0.0f, 1.0f, 0.0f }, yaw);
		w.arms->Update(kDt);
		const Vector3f expected{ Vector3f{ 0.0f, 1.0f, 0.0f } + yaw.RotateVector(Vector3f{ 0.0f, 0.0f, 5.0f }) };
		ExpectNear(w.CameraWorld().translation, expected, 1.0e-2f);
		EXPECT_NEAR(std::fabs(w.CameraWorld().rotation.Dot(yaw)), 1.0f, 1.0e-3f);

		// TargetOffset はワールド、SocketOffset はアーム空間(ヨー 90° で X が Z に回る)。
		w.arm->SetTargetOffset(Vector3f{ 0.0f, 0.5f, 0.0f });
		w.arm->SetSocketOffset(Vector3f{ 1.0f, 0.0f, 0.0f });
		w.arms->Update(kDt);
		const Vector3f expected2{ Vector3f{ 0.0f, 1.5f, 0.0f } + yaw.RotateVector(Vector3f{ 1.0f, 0.0f, 5.0f }) };
		ExpectNear(w.CameraWorld().translation, expected2, 1.0e-2f);
	}

	TEST(SpringArmTest, CollisionProbePullsCameraInFrontOfBlockingWall)
	{
		ArmWorld w{};
		// z = 2.5 に厚み 0.2 の壁(WorldStatic・全 Block)。根元 (0,1,0) → 先端 (0,1,5) を遮る。
		w.SpawnWall(Vector3f{ 0.0f, 1.0f, 2.5f }, Vector3f{ 5.0f, 5.0f, 0.1f });
		w.arms->Update(kDt);
		const float z{ w.CameraWorld().translation.GetZ() };
		// 球(半径 0.12)の中心は壁面(z = 2.4)の手前 = 2.4 - 0.12 付近。
		EXPECT_LT(z, 2.4f);
		EXPECT_GT(z, 2.0f);

		// probe を切れば壁を無視して 5m。
		w.arm->SetDoCollisionTest(false);
		w.arms->Update(kDt);
		EXPECT_NEAR(w.CameraWorld().translation.GetZ(), 5.0f, kTol);
	}

	TEST(SpringArmTest, ProbeIgnoresBodiesThatDoNotBlockTheProbeChannel)
	{
		ArmWorld w{};
		// 壁は Camera チャネル(4)を Ignore → probe(traceChannel 4)には当たらない = 5m のまま。
		PhysicsCollisionProfile wall{};
		wall.SetResponse(4, PhysicsCollisionResponse::Ignore);
		w.SpawnWall(Vector3f{ 0.0f, 1.0f, 2.5f }, Vector3f{ 5.0f, 5.0f, 0.1f }, wall.objectChannel, wall.responses);
		w.arms->Update(kDt);
		EXPECT_NEAR(w.CameraWorld().translation.GetZ(), 5.0f, kTol);
		// probe チャネルを 0(WorldStatic)に変えると当たる。
		w.arm->SetProbeChannel(0);
		w.arms->Update(kDt);
		EXPECT_LT(w.CameraWorld().translation.GetZ(), 2.4f);
	}

	TEST(SpringArmTest, CameraLagFollowsExponentiallyAndIsClamped)
	{
		ArmWorld w{};
		w.arm->SetDoCollisionTest(false);
		w.arm->SetEnableCameraLag(true);
		w.arm->SetCameraLagSpeed(10.0f);
		w.arms->Update(kDt); // 初回はスナップ
		ExpectNear(w.CameraWorld().translation, Vector3f{ 0.0f, 1.0f, 5.0f });

		// 根元を +X 10m へ飛ばす → 1 フレーム(1/60 s)では 1 - e^{-10/60} ≈ 15% だけ追従。
		w.SetPivot(Vector3f{ 10.0f, 1.0f, 0.0f }, Quaternion::Identity);
		w.arms->Update(kDt);
		const float expectedX{ 10.0f * (1.0f - std::exp(-10.0f / 60.0f)) };
		EXPECT_NEAR(w.CameraWorld().translation.GetX(), expectedX, 1.0e-2f);
		// 十分な時間で収束。
		for (int i = 0; i < 600; ++i)
		{
			w.arms->Update(kDt);
		}
		EXPECT_NEAR(w.CameraWorld().translation.GetX(), 10.0f, 1.0e-2f);

		// 最大遅れ距離 1m: 大きく飛んでも遅れは 1m 以内。
		w.arm->SetCameraLagMaxDistance(1.0f);
		w.SetPivot(Vector3f{ 30.0f, 1.0f, 0.0f }, Quaternion::Identity);
		w.arms->Update(kDt);
		EXPECT_GE(w.CameraWorld().translation.GetX(), 29.0f - kTol);
	}

	// 同じ Entity に SpringArm が 2 個(長さ 5 と 2): 処理するのは最初の個体だけ(ラグ状態は Entity 単位 = ArmCount 1、子は 5m)。
	// 最初の個体を外すと 2 個目が「最初」になり、次の Update から 2m になる(WorldTypeIndex.md §4.5 / §7-15。
	// Update の `arm != entity->FindComponentByType<SpringArmComponent>()` のガードを消すと 2 個目が勝って 2m になり落ちる)。
	TEST(SpringArmTest, SecondArmOnSameEntityIsIgnoredUntilFirstIsRemoved)
	{
		ArmWorld w{};
		w.arm->SetDoCollisionTest(false);
		auto* second{ new SpringArmComponent{} };
		second->SetTargetArmLength(2.0f);
		second->SetDoCollisionTest(false);
		w.world.GetEntity(w.pivot)->AddComponent(second);
		ASSERT_EQ(w.world.ComponentCountOf<SpringArmComponent>(), 2u);

		w.arms->Update(kDt);
		EXPECT_EQ(w.arms->ArmCount(), 1u);
		ExpectNear(w.CameraWorld().translation, Vector3f{ 0.0f, 1.0f, 5.0f });
		w.arms->Update(kDt);
		EXPECT_EQ(w.arms->ArmCount(), 1u);
		ExpectNear(w.CameraWorld().translation, Vector3f{ 0.0f, 1.0f, 5.0f });

		// 最初の個体を外す(遅延破棄 → 同期点)。状態は観測者で消え、次の Update で 2 個目が最初の個体として状態を作り直す。
		w.world.GetEntity(w.pivot)->DestroyComponent(w.arm->GetComponentHandle());
		w.world.FlushPendingDestroys();
		w.arm = nullptr;
		EXPECT_EQ(w.arms->ArmCount(), 0u);
		w.arms->Update(kDt);
		EXPECT_EQ(w.arms->ArmCount(), 1u);
		ExpectNear(w.CameraWorld().translation, Vector3f{ 0.0f, 1.0f, 2.0f });
	}

	// ラグ状態の後始末は観測者だけ(Update のスイープは無い): コンポーネントの除去(遅延 → 同期点)で状態が消える。
	// WorldSpringArmAttachment の AddObserver / OnComponentRemoving の Cast 判定を壊すと ArmCount が減らず落ちる。
	TEST(SpringArmTest, RemovingTheArmComponentDropsItsLagState)
	{
		ArmWorld w{};
		w.arm->SetDoCollisionTest(false);
		w.arms->Update(kDt);
		ASSERT_EQ(w.arms->ArmCount(), 1u);

		w.world.GetEntity(w.pivot)->DestroyComponent(w.arm->GetComponentHandle());
		EXPECT_EQ(w.arms->ArmCount(), 1u); // 同期点までは生きている(状態も残る)
		w.world.FlushPendingDestroys();
		w.arm = nullptr;
		EXPECT_EQ(w.arms->ArmCount(), 0u);
		w.arms->Update(kDt); // アームが無い World で回しても状態は増えない
		EXPECT_EQ(w.arms->ArmCount(), 0u);
	}

	// 同上: アーム Entity の破棄(子のカメラ Entity ごと)で状態が消える(OnEntityDestroyed)。
	TEST(SpringArmTest, DestroyingTheArmEntityDropsItsLagState)
	{
		ArmWorld w{};
		w.arm->SetDoCollisionTest(false);
		w.arms->Update(kDt);
		ASSERT_EQ(w.arms->ArmCount(), 1u);

		w.world.DestroyEntity(w.pivot);
		EXPECT_EQ(w.arms->ArmCount(), 1u); // 同期点までは生きている
		w.world.FlushPendingDestroys();
		w.arm = nullptr;
		EXPECT_EQ(w.world.GetEntity(w.pivot), nullptr);
		EXPECT_EQ(w.world.GetEntity(w.camera), nullptr); // 子も一緒に消える
		EXPECT_EQ(w.arms->ArmCount(), 0u);
		w.arms->Update(kDt);
		EXPECT_EQ(w.arms->ArmCount(), 0u);
	}

	TEST(SpringArmTest, InheritYawOffKeepsWorldFacingWhenParentTurns)
	{
		ArmWorld w{};
		w.arm->SetDoCollisionTest(false);
		w.arm->SetInheritYaw(false);
		// アーム Entity のローカル回転は identity。親が居なくても「継がない軸 = ローカル」なので、ヨーは 0 のまま。
		const Quaternion yaw{ Quaternion::FromRotationY(3.14159265f * 0.5f) };
		w.SetPivot(Vector3f{ 0.0f, 1.0f, 0.0f }, yaw);
		w.arms->Update(kDt);
		// ローカル回転 = yaw そのもの(親なし)なので継がなくても同じ … 親を作って確かめる。
		const EntityHandle parent{ w.world.CreateEntity("Parent") };
		auto* parentTransform{ new TransformComponent{} };
		parentTransform->SetLocalTransform(Vector3f{ 0.0f, 0.0f, 0.0f }, yaw, Vector3f{ 1.0f, 1.0f, 1.0f });
		w.world.GetEntity(parent)->AddComponent(parentTransform);
		w.world.NotifyEntityReady(parent);
		GetWorldPhysicsAttachment(w.world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
		w.SetPivot(Vector3f{ 0.0f, 1.0f, 0.0f }, Quaternion::Identity);
		(void)w.world.SetParent(w.pivot, parent);
		w.arms->Update(kDt);
		// 親のヨー 90° を継がない → 後方は依然 +Z(ワールド)。根元は親の回転で回った位置(0,1,0)→(0,1,0)(原点なので不変)。
		ExpectNear(w.CameraWorld().translation, Vector3f{ 0.0f, 1.0f, 5.0f }, 1.0e-2f);
		// 継ぐ設定に戻すと親のヨーに従う。
		w.arm->SetInheritYaw(true);
		w.arms->Update(kDt);
		ExpectNear(w.CameraWorld().translation, yaw.RotateVector(Vector3f{ 0.0f, 1.0f, 5.0f }), 1.0e-2f);
	}
}
