#include <cstdint>
#include <ZnEngine/Entity/EntityHandle.h>
#include <gtest/gtest.h>

#include <ZnScripting/ScriptHost.h>
#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnEngine/Components/CharacterControllerComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnEngine/Tick/TickScheduler.h>

#include <memory>
#include "ScriptTestManagedDirectory.h"

// CharacterVirtual の C# 境界(interop v15: SetMoveVelocity/Jump/GroundState)の実 CoreCLR 往復:
// C++ が床+CharacterControllerComponent 付き "char-player" を用意して接地まで整定し、
// CharacterProbeScript(別 entity=reporter)が SetMoveVelocity(+X 2 m/s)と接地読みを行い、
// 物理を 1 秒回して **CharacterVirtual が実際に動いた**ことを C++ 側の transform 書き戻しで観測する。
namespace zen::test
{
	namespace
	{
		constexpr char8_t kProbeType[]{ u8"ZenManaged.SelfTest.CharacterProbeScript" };
	}

	TEST(ScriptCharacterPhysicsTest, ScriptDrivesCharacterVirtualAndReadsGroundState)
	{
		World world{};
		TickScheduler scheduler{};
		ScriptHost host{ world, scheduler };
		if (!host.Initialize(zen::test::ScriptTestHostDesc()))
		{
			FAIL() << "ZenManaged.dll が見つかりません(dotnet build Engine/Sources/Managed/ZenManaged)。";
		}

		world.Subsystems().Register<WorldPhysicsAttachment>(nullptr); // tick 無し=Step() 手動駆動
		ASSERT_TRUE(world.Subsystems().Initialize());
		WorldPhysicsAttachment& physics{ world.Subsystems().GetRequired<WorldPhysicsAttachment>() };

		// 床(静的箱。上面 y=0)。
		{
			const EntityHandle floor{ world.CreateEntity("floor") };
			Entity* const entity{ world.GetEntity(floor) };
			auto* const transform{ new TransformComponent{} };
			transform->SetLocalTransform(Vector3f{ 0.0f, -0.5f, 0.0f },
				Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f });
			entity->AddComponent(transform);
			auto* const collider{ new BoxColliderComponent{} };
			collider->SetHalfExtents(Vector3f{ 10.0f, 0.5f, 10.0f });
			entity->AddComponent(collider);
			world.NotifyEntityReady(floor);
		}
		// キャラクター(既定カプセル: radius 0.3 / halfHeight 0.6 → 接地時の中心 y=0.9)。
		const EntityHandle player{ world.CreateEntity("char-player") };
		{
			Entity* const entity{ world.GetEntity(player) };
			auto* const transform{ new TransformComponent{} };
			transform->SetLocalTransform(Vector3f{ 0.0f, 1.0f, 0.0f },
				Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f });
			entity->AddComponent(transform);
			entity->AddComponent(new CharacterControllerComponent{});
			world.NotifyEntityReady(player);
		}
		ASSERT_EQ(physics.CharacterCount(), 1u);

		// 接地まで整定(スクリプトが OnGround を読める状態にしておく)。
		for (int i = 0; i < 60; ++i) { physics.Step(1.0f / 60.0f); }

		{
			const std::unique_ptr<ScriptComponentSink> sink{ host.CreateSink() };
			const EntityHandle reporter{ world.CreateEntity("char-reporter") };
			world.GetEntity(reporter)->AddComponent(new TransformComponent{});
			sink->OnScriptAttached(reporter, StringView{ kProbeType }, {});

			// C# が SetMoveVelocity(+X 2 m/s)+接地読み → 以後の固定ステップで CharacterVirtual が動く。
			scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 1.0f / 60.0f, .frameNumber = 1 });
			for (int i = 0; i < 60; ++i) { physics.Step(1.0f / 60.0f); }

			// 境界フラグ(15 = SetMoveVelocity 成功 | GroundState 読める | OnGround | 未結線は false)。
			const TransformComponent* const reporterTransform{
				world.GetEntity(reporter)->FindComponentByType<TransformComponent>() };
			ASSERT_NE(reporterTransform, nullptr);
			EXPECT_EQ(static_cast<int>(reporterTransform->GetLocalTranslation().GetX()), 15);

			// 物理権威の実移動: 1 秒 × 2 m/s ≈ +X 2m・接地高さ維持(物理の書き戻しで観測)。
			const TransformComponent* const playerTransform{
				world.GetEntity(player)->FindComponentByType<TransformComponent>() };
			ASSERT_NE(playerTransform, nullptr);
			EXPECT_NEAR(playerTransform->GetLocalTranslation().GetX(), 2.0f, 0.15f);
			EXPECT_NEAR(playerTransform->GetLocalTranslation().GetY(), 0.9f, 0.05f);

			sink->OnScriptDetached(reporter, StringView{ kProbeType });
		}
		world.Subsystems().Deinitialize();
		host.Shutdown();
	}
}
