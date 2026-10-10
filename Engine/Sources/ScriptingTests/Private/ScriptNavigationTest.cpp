#include <cstdint>
#include <ZnEngine/Entity/EntityHandle.h>
#include <gtest/gtest.h>

#include <ZnScripting/ScriptHost.h>
#include <ZnNavigationIntegration/WorldNavigation.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnEngine/Tick/TickScheduler.h>

#include <memory>
#include "ScriptTestManagedDirectory.h"

// ナビゲーションの C# 境界(interop v39: Navigation.* と NavPathFollower。Docs/Design/Navigation.md N3)の実 CoreCLR 往復:
// C++ が床と、隙間のある壁を置き、NavigationProbeScript(別 entity = reporter)がナビを作り直して経路・最寄り点・レイ・
// 種類の検索・経路追従を試し、結果をビットフラグで自分の X へ書く。
namespace zen::test
{
	namespace
	{
		constexpr char8_t kProbeType[]{ u8"ZenManaged.SelfTest.NavigationProbeScript" };

		void SpawnStaticBox(World& world, const char* name, const Vector3f& center, const Vector3f& halfExtents)
		{
			const EntityHandle id{ world.CreateEntity(name) };
			Entity* const entity{ world.GetEntity(id) };
			auto* const transform{ new TransformComponent{} };
			transform->SetLocalTransform(center, Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f });
			entity->AddComponent(transform);
			auto* const collider{ new BoxColliderComponent{} };
			collider->SetHalfExtents(halfExtents);
			entity->AddComponent(collider);
			world.NotifyEntityReady(id);
		}
	}

	TEST(ScriptNavigationTest, ScriptBuildsQueriesAndFollowsPaths)
	{
		World world{};
		TickScheduler scheduler{};
		ScriptHost host{ world, scheduler };
		if (!host.Initialize(zen::test::ScriptTestHostDesc()))
		{
			FAIL() << "ZenManaged.dll が見つかりません(dotnet build Engine/Sources/Managed/ZenManaged)。";
		}

		world.Subsystems().Register<WorldNavigation>(nullptr); // 描画の tick は要らない
		ASSERT_TRUE(world.Subsystems().Initialize());

		SpawnStaticBox(world, "floor", Vector3f{ 0.0f, -0.1f, 0.0f }, Vector3f{ 10.0f, 0.1f, 10.0f });
		SpawnStaticBox(world, "wall", Vector3f{ 0.0f, 1.0f, -2.0f }, Vector3f{ 0.2f, 1.0f, 8.0f });

		{
			const std::unique_ptr<ScriptComponentSink> sink{ host.CreateSink() };
			const EntityHandle reporter{ world.CreateEntity("nav-reporter") };
			world.GetEntity(reporter)->AddComponent(new TransformComponent{});
			sink->OnScriptAttached(reporter, StringView{ kProbeType }, {});

			scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 1.0f / 60.0f, .frameNumber = 1 });

			const TransformComponent* const reporterTransform{
				world.GetEntity(reporter)->FindComponentByType<TransformComponent>() };
			ASSERT_NE(reporterTransform, nullptr);
			// 255 = 全境界が期待どおり(内訳は NavigationProbeScript のコメント)。
			EXPECT_EQ(static_cast<int32_t>(reporterTransform->GetLocalTranslation().GetX()), 255);

			sink->OnScriptDetached(reporter, StringView{ kProbeType });
		}
		world.Subsystems().Deinitialize();
		host.Shutdown();
	}
}
