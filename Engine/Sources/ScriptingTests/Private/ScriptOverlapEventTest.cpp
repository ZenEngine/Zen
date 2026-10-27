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

// 重なりのイベントの C# 境界(interop v44: OnOverlapBegin / OnOverlapEnd / Physics.OverlapEventsThisStep)の実 CoreCLR 往復:
// C++ が床・受け手の箱("trigger"。クエリ専用 + NotifyOverlaps)・キャラクター("char-player")を用意し、OverlapProbeScript を
// trigger と char-player の両方へ付け、キャラクターを箱へ歩かせる。受け手側と相手側のどちらにも Begin / End が届き、
// 届くのは次の固定ステップの C# の最初(物理の前の 1:1 の結線の中)であることを、報告用 Entity の X で読む。
namespace zen::test
{
	namespace
	{
		constexpr char8_t kProbeType[]{ u8"ZenManaged.SelfTest.OverlapProbeScript" };

		EntityHandle SpawnWithTransform(World& world, const char* name, const Vector3f& position)
		{
			const EntityHandle id{ world.CreateEntity(name) };
			auto* const transform{ new TransformComponent{} };
			transform->SetLocalTransform(position, Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f });
			world.GetEntity(id)->AddComponent(transform);
			return id;
		}

		[[nodiscard]] Vector3f ReadReport(World& world, const EntityHandle reporter)
		{
			const TransformComponent* const transform{ world.GetEntity(reporter)->FindComponentByType<TransformComponent>() };
			return transform != nullptr ? transform->GetLocalTranslation() : Vector3f{ -1.0f, -1.0f, -1.0f };
		}
	}

	TEST(ScriptOverlapEventTest, BeginAndEndReachBothSidesAtFixedStepStart)
	{
		World world{};
		TickScheduler scheduler{};
		ScriptHost host{ world, scheduler };
		if (!host.Initialize(zen::test::ScriptTestHostDesc()))
		{
			FAIL() << "ZenManaged.dll が見つかりません(dotnet build Engine/Sources/Managed/ZenManaged)。";
		}
		world.Subsystems().Register<WorldPhysicsAttachment>(nullptr); // tick 無し = Step() 手動駆動
		ASSERT_TRUE(world.Subsystems().Initialize());
		WorldPhysicsAttachment& physics{ world.Subsystems().GetRequired<WorldPhysicsAttachment>() };

		// 床(上面 y = 0)。
		{
			const EntityHandle floor{ SpawnWithTransform(world, "floor", Vector3f{ 0.0f, -0.5f, 0.0f }) };
			auto* const collider{ new BoxColliderComponent{} };
			collider->SetHalfExtents(Vector3f{ 50.0f, 0.5f, 50.0f });
			world.GetEntity(floor)->AddComponent(collider);
			world.NotifyEntityReady(floor);
			physics.SyncBindings();
		}
		// 受け手の箱(x 2.5..3.5)。
		const EntityHandle trigger{ SpawnWithTransform(world, "trigger", Vector3f{ 3.0f, 1.1f, 0.0f }) }; // 底 y 0.1 = 床には触れない(触れると床と組になる)
		{
			auto* const collider{ new BoxColliderComponent{} };
			collider->SetHalfExtents(Vector3f{ 0.5f, 1.0f, 0.5f });
			collider->SetQueryOnly(true);
			collider->SetNotifyOverlaps(true);
			world.GetEntity(trigger)->AddComponent(collider);
			world.NotifyEntityReady(trigger);
			physics.SyncBindings();
		}
		// キャラクター(既定カプセル。接地後の中心 y = 0.9)。
		const EntityHandle player{ SpawnWithTransform(world, "char-player", Vector3f{ 0.0f, 1.0f, 0.0f }) };
		world.GetEntity(player)->AddComponent(new CharacterControllerComponent{});
		world.NotifyEntityReady(player);
		physics.SyncBindings();
		ASSERT_EQ(physics.CharacterCount(), 1u);
		ASSERT_TRUE(physics.SetCharacterVelocity(player, Vector3f{ 0.0f, -2.0f, 0.0f }));
		for (int32_t i{ 0 }; i < 60; ++i) { physics.Step(1.0f / 60.0f); }
		EXPECT_TRUE(physics.PendingOverlapEvents().empty());

		// 報告用 Entity(スクリプトは自分の Transform を書かない = Static のボディが動かない)。
		const EntityHandle reportTrigger{ SpawnWithTransform(world, "overlap-report-trigger", Vector3f{}) };
		const EntityHandle reportCharacter{ SpawnWithTransform(world, "overlap-report-character", Vector3f{}) };

		// 本番と同じ結線: 物理の固定ステップの直前に C# の FixedStep(重なりの配り → スクリプト)が 1:1 で走る。
		// 配りの時機の観測: 保留が有る状態で始まった最初の固定ステップの番号(1 始まり)。
		// (InplaceFunction の容量 32 バイトに収めるため、捕まえるものを 1 つの構造体にまとめる)
		struct PreStepContext
		{
			WorldPhysicsAttachment& physics;
			ScriptHost& host;
			World& world;
			int32_t stepIndex{ 0 };
			int32_t deliveryStep{ 0 };
		} preStep{ physics, host, world };
		int32_t& deliveryStep{ preStep.deliveryStep };
		physics.SetPreStepCallback([&preStep](const float dt)
		{
			++preStep.stepIndex;
			if (preStep.deliveryStep == 0 && !preStep.physics.PendingOverlapEvents().empty())
			{
				preStep.deliveryStep = preStep.stepIndex;
			}
			preStep.host.FixedStep(preStep.world, dt);
		});
		host.SetFixedStepExternallyDriven(true);
		{
			const std::unique_ptr<ScriptComponentSink> sink{ host.CreateSink() };
			sink->OnScriptAttached(trigger, StringView{ kProbeType }, {});
			sink->OnScriptAttached(player, StringView{ kProbeType }, {});
			scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 1.0f / 60.0f, .frameNumber = 1 });

			// +X へ 2 m/s: 約 1.1 秒で箱に入り、約 1.9 秒で出る。
			ASSERT_TRUE(physics.SetCharacterVelocity(player, Vector3f{ 2.0f, 0.0f, 0.0f }));
			for (int32_t i{ 0 }; i < 180; ++i) { physics.Step(1.0f / 60.0f); }

			// 受け手側: Begin(相手 = キャラクター・個体が引ける・自分が受け手・この歩のイベントは 1 件・Initial ではない)+ End(Left)。
			const Vector3f trigger_report{ ReadReport(world, reportTrigger) };
			EXPECT_EQ(static_cast<int32_t>(trigger_report.GetX()), 1 | 2 | 4 | 8 | 16 | 32 | 128 | 256);
			// 相手側(キャラクターの Entity のスクリプト)にも同じ Begin / End が届く(自分は相手側)。
			const Vector3f character_report{ ReadReport(world, reportCharacter) };
			EXPECT_EQ(static_cast<int32_t>(character_report.GetX()), 1 | 2 | 4 | 64 | 16 | 32 | 128 | 256);
			// それぞれ Begin 1 回・End 1 回(二重に配らない)。
			EXPECT_EQ(static_cast<int32_t>(trigger_report.GetZ()), 11);
			EXPECT_EQ(static_cast<int32_t>(character_report.GetZ()), 11);
			// 配りはその固定ステップのスクリプトの FixedStep より**前**: Begin の時点で完了していた FixedStep は「届いた歩 - 1」回。
			ASSERT_GT(deliveryStep, 0);
			EXPECT_EQ(static_cast<int32_t>(trigger_report.GetY()), deliveryStep - 1);
			EXPECT_EQ(static_cast<int32_t>(character_report.GetY()), deliveryStep - 1);
			// 配った後は物理側に残らない(次のステップで二重に配らない)。
			EXPECT_TRUE(physics.PendingOverlapEvents().empty());
			EXPECT_EQ(physics.OverlapPairCount(), 0u);

			sink->OnScriptDetached(trigger, StringView{ kProbeType });
			sink->OnScriptDetached(player, StringView{ kProbeType });
		}
		physics.SetPreStepCallback({});
		host.SetFixedStepExternallyDriven(false);
		world.Subsystems().Deinitialize();
		host.Shutdown();
	}
}
