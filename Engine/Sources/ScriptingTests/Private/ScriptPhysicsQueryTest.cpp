#include <cstdint>
#include <ZnEngine/Entity/EntityHandle.h>
#include <gtest/gtest.h>

#include <ZnScripting/ScriptHost.h>
#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h>
#include <ZnPhysicsIntegration/WorldQueryAttachment.h>
#include <ZnPhysics/PhysicsTypes.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnEngine/Tick/TickScheduler.h>

#include <memory>
#include "ScriptTestManagedDirectory.h"

// 物理クエリの C# 境界(interop v32: Physics.CastRay / QueryCastRay / QueryCastBox)の実 CoreCLR 往復:
// C++ が床("floor")と、その上の静的な箱("box"。種別チャネル 1・Visibility を Ignore)を用意し、
// PhysicsQueryProbeScript(別 entity=reporter)がレイ/スイープを撃って結果をビットフラグで自分の X へ書く。
namespace zen::test
{
	namespace
	{
		constexpr char8_t kProbeType[]{ u8"ZenManaged.SelfTest.PhysicsQueryProbeScript" };

		EntityHandle SpawnStaticBox(World& world, const char* name, const Vector3f& center, const Vector3f& halfExtents,
			const PhysicsCollisionProfile& profile)
		{
			const EntityHandle id{ world.CreateEntity(name) };
			Entity* const entity{ world.GetEntity(id) };
			auto* const transform{ new TransformComponent{} };
			transform->SetLocalTransform(center, Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f });
			entity->AddComponent(transform);
			auto* const collider{ new BoxColliderComponent{} };
			collider->SetHalfExtents(halfExtents);
			collider->SetObjectChannel(profile.objectChannel);
			collider->SetCollisionResponses(profile.responses);
			entity->AddComponent(collider);
			world.NotifyEntityReady(id);
			GetWorldPhysicsAttachment(world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
			return id;
		}
	}

	TEST(ScriptPhysicsQueryTest, ScriptCastsRaysAndBoxesWithChannelFilters)
	{
		World world{};
		TickScheduler scheduler{};
		ScriptHost host{ world, scheduler };
		if (!host.Initialize(zen::test::ScriptTestHostDesc()))
		{
			FAIL() << "ZenManaged.dll が見つかりません(dotnet build Engine/Sources/Managed/ZenManaged)。";
		}

		world.Subsystems().Register<WorldPhysicsAttachment>(nullptr); // tick 無し=Step() 手動駆動
		world.Subsystems().Register<WorldQueryAttachment>(nullptr);   // ボディ無しクエリ層(同期構築)
		ASSERT_TRUE(world.Subsystems().Initialize());
		WorldPhysicsAttachment& physics{ world.Subsystems().GetRequired<WorldPhysicsAttachment>() };

		// 床(上面 y=0・WorldStatic 全 Block)と箱(中心 (0,1,0)・半辺 0.5 = 上面 y=1.5・種別 1・Visibility(3) を Ignore)。
		(void)SpawnStaticBox(world, "floor", Vector3f{ 0.0f, -0.5f, 0.0f }, Vector3f{ 10.0f, 0.5f, 10.0f }, PhysicsCollisionProfile{});
		PhysicsCollisionProfile boxProfile{};
		boxProfile.objectChannel = 1;
		boxProfile.SetResponse(3, PhysicsCollisionResponse::Ignore);
		(void)SpawnStaticBox(world, "box", Vector3f{ 0.0f, 1.0f, 0.0f }, Vector3f{ 0.5f, 0.5f, 0.5f }, boxProfile);
		ASSERT_EQ(physics.BindingCount(), 2u);

		{
			const std::unique_ptr<ScriptComponentSink> sink{ host.CreateSink() };
			const EntityHandle reporter{ world.CreateEntity("query-reporter") };
			world.GetEntity(reporter)->AddComponent(new TransformComponent{});
			sink->OnScriptAttached(reporter, StringView{ kProbeType }, {});

			scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 1.0f / 60.0f, .frameNumber = 1 });

			const TransformComponent* const reporterTransform{
				world.GetEntity(reporter)->FindComponentByType<TransformComponent>() };
			ASSERT_NE(reporterTransform, nullptr);
			// 255 = 全境界が期待どおり(内訳は PhysicsQueryProbeScript のコメント)。
			EXPECT_EQ(static_cast<int>(reporterTransform->GetLocalTranslation().GetX()), 255);

			sink->OnScriptDetached(reporter, StringView{ kProbeType });
		}
		world.Subsystems().Deinitialize();
		host.Shutdown();
	}
}
