// C# の同梱スクリプト ZenManaged.SpringArm(カメラブーム。Docs/Design/SpringArm.md)の実 CoreCLR 往復:
// C++ が根元(pivot)と子のカメラ Entity を用意し、SpringArm をカメラに付けて PreRender を回し、カメラのローカル姿勢で
// 「根元の後方 TargetArmLength」「遮蔽物の手前(球スイープ)」「probe チャネルに Block でない物は無視」「位置のラグ」を観測する。
// 旧 C++ 実装(WorldSpringArmAttachment)の PhysicsTests/SpringArmTest から移植。
#include <ZnScripting/ScriptHost.h>
#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include "ScriptTestManagedDirectory.h"

namespace zen::test
{
	namespace
	{
		constexpr char8_t kSpringArmType[]{ u8"ZenManaged.SpringArm" };
		constexpr char8_t kLagProbeType[]{ u8"ZenManaged.SelfTest.SpringArmLagProbeScript" };
		constexpr float kDt{ 1.0f / 60.0f };
		constexpr uint64_t kBlockAll{ 0xAAAAAAAAAAAAAAAAull }; // 2 bit × 32 チャネル = Block(コンポーネントの既定と同じ)
		constexpr int32_t kCameraChannel{ 4 };

		struct SpringArmWorld final
		{
			World world{};
			TickScheduler scheduler{};
			ScriptHost host{ world, scheduler };
			WorldPhysicsAttachment* physics{ nullptr };
			std::unique_ptr<ScriptComponentSink> sink{};
			EntityHandle pivot{};
			EntityHandle camera{};
			uint32_t frame{ 1 };

			[[nodiscard]] bool Boot()
			{
				if (!host.Initialize(zen::test::ScriptTestHostDesc()))
				{
					return false;
				}
				world.Subsystems().Register<WorldPhysicsAttachment>(nullptr); // tick 無し = 手動
				(void)world.Subsystems().Initialize();
				physics = &world.Subsystems().GetRequired<WorldPhysicsAttachment>();
				sink = host.CreateSink();
				return true;
			}

			~SpringArmWorld()
			{
				sink.reset();
				world.Subsystems().Deinitialize();
				host.Shutdown();
			}

			[[nodiscard]] EntityHandle Spawn(const char* name, const Vector3f& position, const Quaternion& rotation = Quaternion::Identity)
			{
				const EntityHandle id{ world.CreateEntity(name) };
				auto* const transform{ new TransformComponent{} };
				transform->SetLocalTransform(position, rotation, Vector3f{ 1.0f, 1.0f, 1.0f });
				world.GetEntity(id)->AddComponent(transform);
				return id;
			}

			void Ready(const EntityHandle id)
			{
				world.NotifyEntityReady(id);
				physics->SyncBindings();
			}

			/** 根元(pivot)と、その子のカメラ(SpringArm 付き)。 */
			void MakeRig(const Vector3f& pivotPosition, const Quaternion& pivotRotation = Quaternion::Identity)
			{
				pivot = Spawn("pivot", pivotPosition, pivotRotation);
				Ready(pivot);
				camera = Spawn("camera", Vector3f{ 0.0f, 0.0f, 0.0f });
				ASSERT_TRUE(world.SetParent(camera, pivot));
				Ready(camera);
				sink->OnScriptAttached(camera, StringView{ kSpringArmType }, {});
			}

			/** 遮蔽物(静的箱)。responses = 応答表(既定 = 全チャネル Block)。 */
			EntityHandle MakeWall(const Vector3f& center, const Vector3f& halfExtents, const uint64_t responses = kBlockAll)
			{
				const EntityHandle id{ Spawn("wall", center) };
				auto* const collider{ new BoxColliderComponent{} };
				collider->SetHalfExtents(halfExtents);
				collider->SetCollisionResponses(responses);
				world.GetEntity(id)->AddComponent(collider);
				Ready(id);
				return id;
			}

			/** PreRender を 1 回(= SpringArm が置く)。 */
			void Place(const float dt = kDt)
			{
				scheduler.Tick(TickGroup::PreRender, TickInfo{ .deltaSeconds = dt, .frameNumber = frame++ });
			}

			[[nodiscard]] Vector3f CameraLocal()
			{
				return world.GetEntity(camera)->FindComponentByType<TransformComponent>()->GetLocalTranslation();
			}

			[[nodiscard]] Quaternion CameraLocalRotation()
			{
				return world.GetEntity(camera)->FindComponentByType<TransformComponent>()->GetLocalRotation();
			}

			void MovePivot(const Vector3f& position)
			{
				TransformComponent* const transform{ world.GetEntity(pivot)->FindComponentByType<TransformComponent>() };
				transform->SetLocalTransform(position, transform->GetLocalRotation(), transform->GetLocalScale());
			}
		};
	}

	// 根元の後方(根元の +Z)へ TargetArmLength(既定 3 m)。根元が回っていても、子のローカルでは (0, 0, 3) で向きは単位。
	TEST(ScriptSpringArmTest, PlacesCameraBehindPivotAlongPivotRotation)
	{
		SpringArmWorld w{};
		if (!w.Boot())
		{
			FAIL() << "ZenManaged.dll が見つかりません(dotnet build Engine/Sources/Managed/ZenManaged)。";
		}
		w.MakeRig(Vector3f{ 1.0f, 2.0f, 3.0f }, Quaternion::FromRotationY(1.5707963f));
		w.Place();
		const Vector3f local{ w.CameraLocal() };
		EXPECT_NEAR(local.GetX(), 0.0f, 1e-3f);
		EXPECT_NEAR(local.GetY(), 0.0f, 1e-3f);
		EXPECT_NEAR(local.GetZ(), 3.0f, 1e-3f);
		EXPECT_NEAR(std::fabs(w.CameraLocalRotation().Dot(Quaternion::Identity)), 1.0f, 1e-4f) << "アームの向き = 根元の向き = 子のローカルでは単位";
	}

	// 根元と先端の間に Block の壁: 球スイープで壁の手前(表面から probe 半径ぶん)に止まる。
	TEST(ScriptSpringArmTest, CollisionProbePullsCameraInFrontOfBlockingWall)
	{
		SpringArmWorld w{};
		if (!w.Boot())
		{
			FAIL() << "ZenManaged.dll が見つかりません(dotnet build Engine/Sources/Managed/ZenManaged)。";
		}
		(void)w.MakeWall(Vector3f{ 0.0f, 0.0f, 2.0f }, Vector3f{ 2.0f, 2.0f, 0.5f }); // 手前の面 z = 1.5
		w.MakeRig(Vector3f{ 0.0f, 0.0f, 0.0f });
		w.Place();
		const Vector3f local{ w.CameraLocal() };
		EXPECT_NEAR(local.GetZ(), 1.5f - 0.12f, 0.05f) << "球の中心は表面から ProbeSize(0.12)ぶん手前";
		EXPECT_NEAR(local.GetX(), 0.0f, 1e-3f);
	}

	// 壁の応答が Camera チャネル(4)に Block でなければ probe は当たらない = 先端まで伸びる。
	TEST(ScriptSpringArmTest, ProbeIgnoresBodiesThatDoNotBlockTheProbeChannel)
	{
		SpringArmWorld w{};
		if (!w.Boot())
		{
			FAIL() << "ZenManaged.dll が見つかりません(dotnet build Engine/Sources/Managed/ZenManaged)。";
		}
		const uint64_t ignoreCamera{ kBlockAll & ~(0x3ull << (kCameraChannel * 2)) }; // Camera チャネルだけ Ignore
		(void)w.MakeWall(Vector3f{ 0.0f, 0.0f, 2.0f }, Vector3f{ 2.0f, 2.0f, 0.5f }, ignoreCamera);
		w.MakeRig(Vector3f{ 0.0f, 0.0f, 0.0f });
		w.Place();
		EXPECT_NEAR(w.CameraLocal().GetZ(), 3.0f, 1e-3f);
	}

	// 位置のラグ(SelfTest の probe が EnableCameraLag / CameraLagSpeed 10 を入れる): 初回はスナップ、根元が 1 m 動いた後の
	// dt 0.1 秒では 1 − e^(−1) = 0.632 だけ追う = 子のローカルでは x が −0.368。
	TEST(ScriptSpringArmTest, CameraLagFollowsExponentially)
	{
		SpringArmWorld w{};
		if (!w.Boot())
		{
			FAIL() << "ZenManaged.dll が見つかりません(dotnet build Engine/Sources/Managed/ZenManaged)。";
		}
		w.MakeRig(Vector3f{ 0.0f, 0.0f, 0.0f });
		w.sink->OnScriptAttached(w.camera, StringView{ kLagProbeType }, {});
		w.Place(); // 初回 = スナップ
		EXPECT_NEAR(w.CameraLocal().GetX(), 0.0f, 1e-3f);
		w.MovePivot(Vector3f{ 1.0f, 0.0f, 0.0f });
		w.Place(0.1f);
		const Vector3f local{ w.CameraLocal() };
		EXPECT_NEAR(local.GetX(), -(1.0f - 0.6321206f), 1e-2f) << "根元が 1 m 進み、カメラは 0.632 m だけ追う";
		EXPECT_NEAR(local.GetZ(), 3.0f, 1e-3f);
		// 長く回せば追いつく。
		for (int32_t i{ 0 }; i < 120; ++i)
		{
			w.Place(0.1f);
		}
		EXPECT_NEAR(w.CameraLocal().GetX(), 0.0f, 1e-3f);
	}
}
