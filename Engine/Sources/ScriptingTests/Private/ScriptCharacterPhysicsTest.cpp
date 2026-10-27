#include <cstdint>
#include <ZnEngine/Entity/EntityHandle.h>
#include <gtest/gtest.h>

#include <ZnScripting/ScriptHost.h>
#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnEngine/Components/CharacterControllerComponent.h>
#include <ZnEngine/Components/RigidBodyComponent.h>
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
			GetWorldPhysicsAttachment(world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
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
			GetWorldPhysicsAttachment(world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
		}
		ASSERT_EQ(physics.CharacterCount(), 1u);

		// 接地まで整定(スクリプトが OnGround を読める状態にしておく)。エンジンは重力を掛けないので下向きの速度で降ろす。
		ASSERT_TRUE(physics.SetCharacterVelocity(player, Vector3f{ 0.0f, -2.0f, 0.0f }));
		for (int i = 0; i < 60; ++i) { physics.Step(1.0f / 60.0f); }
		ASSERT_TRUE(physics.SetCharacterVelocity(player, Vector3f{ 0.0f, 0.0f, 0.0f }));
		// 本番と同じ結線: 物理の固定ステップの直前に C# の FixedStep(標準の歩行を含む)が 1:1 で走る。
		physics.SetPreStepCallback([&host, &world](const float dt) { host.FixedStep(world, dt); });
		host.SetFixedStepExternallyDriven(true);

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
		// 固定ステップの駆動元は managed 側の静的な状態(プロセス内のホストで共有)= 後のテストへ持ち越さないよう戻す。
		physics.SetPreStepCallback({});
		host.SetFixedStepExternallyDriven(false);
		world.Subsystems().Deinitialize();
		host.Shutdown();
	}

	/**
	* C# の固定ステップとキャラクターの解き方が 1:1 で対応する(CharacterPhysics.md §2)。1 回の Step で 0 / 1 / 複数の固定ステップが
	* 進むとき、C# がステップごとに違う速度を渡し、その全部が順に効く。上向きの速度は消されず、重力も足されない。
	* 結線を外す・二重に駆動する・Y を捨てる、のどれでも落ちる。
	*/
	TEST(ScriptCharacterPhysicsTest, FixedStepVelocityAppliesPerSubStep)
	{
		World world{};
		TickScheduler scheduler{};
		ScriptHost host{ world, scheduler };
		if (!host.Initialize(zen::test::ScriptTestHostDesc()))
		{
			FAIL() << "ZenManaged.dll が見つかりません(dotnet build Engine/Sources/Managed/ZenManaged)。";
		}
		world.Subsystems().Register<WorldPhysicsAttachment>(nullptr);
		ASSERT_TRUE(world.Subsystems().Initialize());
		WorldPhysicsAttachment& physics{ world.Subsystems().GetRequired<WorldPhysicsAttachment>() };
		{
			const EntityHandle floor{ world.CreateEntity("floor") };
			Entity* const entity{ world.GetEntity(floor) };
			auto* const transform{ new TransformComponent{} };
			transform->SetLocalTransform(Vector3f{ 0.0f, -0.5f, 0.0f }, Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f });
			entity->AddComponent(transform);
			auto* const collider{ new BoxColliderComponent{} };
			collider->SetHalfExtents(Vector3f{ 100.0f, 0.5f, 100.0f });
			entity->AddComponent(collider);
			world.NotifyEntityReady(floor);
			GetWorldPhysicsAttachment(world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
		}
		const EntityHandle player{ world.CreateEntity("char-player") };
		{
			Entity* const entity{ world.GetEntity(player) };
			auto* const transform{ new TransformComponent{} };
			transform->SetLocalTransform(Vector3f{ 0.0f, 1.0f, 0.0f }, Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f });
			entity->AddComponent(transform);
			entity->AddComponent(new CharacterControllerComponent{});
			world.NotifyEntityReady(player);
			GetWorldPhysicsAttachment(world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
		}
		ASSERT_TRUE(physics.SetCharacterVelocity(player, Vector3f{ 0.0f, -2.0f, 0.0f }));
		for (int32_t i{ 0 }; i < 60; ++i) { physics.Step(1.0f / 60.0f); }

		int32_t nativeSteps{ 0 }; // 物理が実際に進めた固定ステップの数(C# の回数と 1:1 で一致すること)
		physics.SetPreStepCallback([&host, &world, &nativeSteps](const float dt)
			{
				++nativeSteps;
				host.FixedStep(world, dt);
			});
		host.SetFixedStepExternallyDriven(true);
		constexpr char8_t kStepProbe[]{ u8"ZenManaged.SelfTest.CharacterStepProbeScript" };
		const std::unique_ptr<ScriptComponentSink> sink{ host.CreateSink() };
		const EntityHandle reporter{ world.CreateEntity("char-step-reporter") };
		world.GetEntity(reporter)->AddComponent(new TransformComponent{});
		sink->OnScriptAttached(reporter, StringView{ kStepProbe }, {});

		constexpr float kDt{ 1.0f / 60.0f };
		WorldPhysicsAttachment::CharacterState start{};
		ASSERT_TRUE(physics.TryGetCharacterState(player, start));
		const auto stepsSeen = [&]()
		{
			return static_cast<int32_t>(world.GetEntity(reporter)->FindComponentByType<TransformComponent>()->GetLocalTranslation().GetX() + 0.5f);
		};
		// プローブは k 回目の固定ステップで速度 (k, 0, 0) を渡す(k = 1..20)= x の移動量は Σk × dt。
		const auto expectedX = [&](const int32_t steps) { return start.position.GetX() + kDt * static_cast<float>(steps * (steps + 1) / 2); };
		// 1 回の Step で 0 / 1 / 複数の固定ステップが進む計画(回数は浮動小数のため物理の実数で照合する)。
		const float plan[]{ kDt, 3.2f * kDt, 0.4f * kDt, 0.7f * kDt, 2.5f * kDt };
		bool sawZero{ false };
		bool sawMany{ false };
		for (size_t i{ 0 }; i < std::size(plan); ++i)
		{
			const int32_t before{ nativeSteps };
			physics.Step(plan[i]);
			sawZero = sawZero || nativeSteps == before;
			sawMany = sawMany || nativeSteps - before >= 2;
			ASSERT_EQ(stepsSeen(), nativeSteps) << "C# の固定ステップの回数が物理のステップと合わない(" << i << ")";
			WorldPhysicsAttachment::CharacterState state{};
			ASSERT_TRUE(physics.TryGetCharacterState(player, state));
			EXPECT_NEAR(state.position.GetX(), expectedX(nativeSteps), 2e-3f) << "ステップごとの速度が順に効いていない(" << i << ")";
		}
		EXPECT_TRUE(sawZero) << "前提: 固定ステップが 0 回のフレームを含む";
		EXPECT_TRUE(sawMany) << "前提: 1 回の Step で複数の固定ステップが進むフレームを含む";
		while (nativeSteps < 20) { physics.Step(kDt); } // 20 ステップまで
		ASSERT_EQ(stepsSeen(), 20);
		WorldPhysicsAttachment::CharacterState beforeUp{};
		ASSERT_TRUE(physics.TryGetCharacterState(player, beforeUp));
		// 21 ステップ目からプローブは (0, 3, 0) を渡す: 10 ステップで y が 0.5 上がる(重力は足されない)。
		for (int32_t i{ 0 }; i < 10; ++i) { physics.Step(kDt); }
		WorldPhysicsAttachment::CharacterState afterUp{};
		ASSERT_TRUE(physics.TryGetCharacterState(player, afterUp));
		EXPECT_NEAR(afterUp.position.GetY() - beforeUp.position.GetY(), 0.5f, 0.02f) << "上向きの速度が消された / 重力が足された";

		sink->OnScriptDetached(reporter, StringView{ kStepProbe });
		// 固定ステップの駆動元は managed 側の静的な状態(プロセス内のホストで共有)= 後のテストへ持ち越さないよう戻す。
		physics.SetPreStepCallback({});
		host.SetFixedStepExternallyDriven(false);
		world.Subsystems().Deinitialize();
		host.Shutdown();
	}

	/**
	* ワールド姿勢の読み口(Entity.GetWorldTransform。PhysicsDisplayInterpolation.md §3.4)の実 CoreCLR 往復:
	* 歩いているキャラクターを「歩を進めないフレーム」で読むと、Transform は物理の位置より後ろ(直前 2 歩の補間)で、
	* CharacterControllerComponent.TryGetState は物理の結果のまま。C++ 側の ComputeWorldTransform と同じ値が C# に届く。
	*/
	TEST(ScriptCharacterPhysicsTest, ScriptReadsInterpolatedTransformBetweenFixedSteps)
	{
		World world{};
		TickScheduler scheduler{};
		ScriptHost host{ world, scheduler };
		if (!host.Initialize(zen::test::ScriptTestHostDesc()))
		{
			FAIL() << "ZenManaged.dll が見つかりません(dotnet build Engine/Sources/Managed/ZenManaged)。";
		}
		world.Subsystems().Register<WorldPhysicsAttachment>(nullptr);
		ASSERT_TRUE(world.Subsystems().Initialize());
		WorldPhysicsAttachment& physics{ world.Subsystems().GetRequired<WorldPhysicsAttachment>() };
		{
			const EntityHandle floor{ world.CreateEntity("floor") };
			Entity* const entity{ world.GetEntity(floor) };
			auto* const transform{ new TransformComponent{} };
			transform->SetLocalTransform(Vector3f{ 0.0f, -0.5f, 0.0f }, Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f });
			entity->AddComponent(transform);
			auto* const collider{ new BoxColliderComponent{} };
			collider->SetHalfExtents(Vector3f{ 100.0f, 0.5f, 100.0f });
			entity->AddComponent(collider);
			world.NotifyEntityReady(floor);
			GetWorldPhysicsAttachment(world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
		}
		const EntityHandle player{ world.CreateEntity("char-player") };
		{
			Entity* const entity{ world.GetEntity(player) };
			auto* const transform{ new TransformComponent{} };
			transform->SetLocalTransform(Vector3f{ 0.0f, 1.0f, 0.0f }, Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f });
			entity->AddComponent(transform);
			entity->AddComponent(new CharacterControllerComponent{});
			world.NotifyEntityReady(player);
			GetWorldPhysicsAttachment(world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
		}
		constexpr float kDt{ 1.0f / 60.0f };
		ASSERT_TRUE(physics.SetCharacterVelocity(player, Vector3f{ 0.0f, -2.0f, 0.0f }));
		for (int32_t i{ 0 }; i < 60; ++i) { physics.Step(kDt); }
		ASSERT_TRUE(physics.SetCharacterVelocity(player, Vector3f{ 5.0f, 0.0f, 0.0f }));
		for (int32_t i{ 0 }; i < 60; ++i) { physics.Step(kDt); }

		constexpr char8_t kProbe[]{ u8"ZenManaged.SelfTest.DisplayPoseProbeScript" };
		const std::unique_ptr<ScriptComponentSink> sink{ host.CreateSink() };
		const EntityHandle reporter{ world.CreateEntity("display-reporter") };
		world.GetEntity(reporter)->AddComponent(new TransformComponent{});
		sink->OnScriptAttached(reporter, StringView{ kProbe }, {});

		physics.Step(0.4f * kDt); // 歩を進めないフレーム(余り 0.4 歩 = 表示は直前の歩の 40% の位置)
		ASSERT_GT(physics.Accumulator(), 0.0f);
		scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 0.4f * kDt, .frameNumber = 1 });

		const Vector3f reported{ world.GetEntity(reporter)->FindComponentByType<TransformComponent>()->GetLocalTranslation() };
		ASSERT_EQ(static_cast<int32_t>(reported.GetZ() + 0.5f), 3) << "Transform と物理の状態の両方が読めること";
		WorldPhysicsAttachment::CharacterState state{};
		ASSERT_TRUE(physics.TryGetCharacterState(player, state));
		EXPECT_FLOAT_EQ(reported.GetY(), state.position.GetX()) << "TryGetState は物理の結果のまま";
		EXPECT_NEAR(reported.GetX(), ComputeWorldTransform(world, player).translation.GetX(), 1e-5f) << "C# のワールド位置が C++ と違う";
		EXPECT_NEAR(state.position.GetX() - reported.GetX(), 0.6f * 5.0f * kDt, 2e-3f) << "Transform は直前の歩の補間(物理より 0.6 歩後ろ)";

		sink->OnScriptDetached(reporter, StringView{ kProbe });
		world.Subsystems().Deinitialize();
		host.Shutdown();
	}

	/**
	* C# から剛体の**物理の**姿勢(RigidBodyComponent.TryGetPose = 最新の固定ステップの結果)が読め、
	* Entity.GetWorldTransform(補間値)と別物であること(PhysicsDisplayInterpolation.md §3.4)。
	*/
	TEST(ScriptCharacterPhysicsTest, ScriptReadsRigidBodyPhysicsPose)
	{
		World world{};
		TickScheduler scheduler{};
		ScriptHost host{ world, scheduler };
		if (!host.Initialize(zen::test::ScriptTestHostDesc()))
		{
			FAIL() << "ZenManaged.dll が見つかりません(dotnet build Engine/Sources/Managed/ZenManaged)。";
		}
		world.Subsystems().Register<WorldPhysicsAttachment>(nullptr);
		ASSERT_TRUE(world.Subsystems().Initialize());
		WorldPhysicsAttachment& physics{ world.Subsystems().GetRequired<WorldPhysicsAttachment>() };
		const EntityHandle box{ world.CreateEntity("rigid-box") };
		{
			Entity* const entity{ world.GetEntity(box) };
			auto* const transform{ new TransformComponent{} };
			transform->SetLocalTransform(Vector3f{ 0.0f, 10.0f, 0.0f }, Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f });
			entity->AddComponent(transform);
			auto* const collider{ new BoxColliderComponent{} };
			collider->SetHalfExtents(Vector3f{ 0.5f, 0.5f, 0.5f });
			entity->AddComponent(collider);
			auto* const rigidBody{ new RigidBodyComponent{} };
			rigidBody->SetMotionType(PhysicsBodyMotion::Dynamic);
			entity->AddComponent(rigidBody);
			world.NotifyEntityReady(box);
			GetWorldPhysicsAttachment(world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
		}
		constexpr float kDt{ 1.0f / 60.0f };
		for (int32_t i{ 0 }; i < 30; ++i) { physics.Step(kDt); } // 自由落下(毎歩動く)

		constexpr char8_t kProbe[]{ u8"ZenManaged.SelfTest.RigidBodyPoseProbeScript" };
		const std::unique_ptr<ScriptComponentSink> sink{ host.CreateSink() };
		const EntityHandle reporter{ world.CreateEntity("pose-reporter") };
		world.GetEntity(reporter)->AddComponent(new TransformComponent{});
		sink->OnScriptAttached(reporter, StringView{ kProbe }, {});

		physics.Step(0.4f * kDt); // 歩を進めないフレーム(表示は直前の歩の 40%)
		ASSERT_GT(physics.Accumulator(), 0.0f);
		scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 0.4f * kDt, .frameNumber = 1 });

		const Vector3f reported{ world.GetEntity(reporter)->FindComponentByType<TransformComponent>()->GetLocalTranslation() };
		ASSERT_EQ(static_cast<int32_t>(reported.GetZ() + 0.5f), 3) << "Transform と剛体の物理姿勢の両方が読めること";
		Vector3f physicsPosition{};
		Quaternion physicsRotation{};
		ASSERT_TRUE(physics.TryGetBodyPose(box, physicsPosition, physicsRotation));
		EXPECT_FLOAT_EQ(reported.GetY(), physicsPosition.GetY()) << "TryGetPose は物理の結果のまま";
		EXPECT_NEAR(reported.GetX(), ComputeWorldTransform(world, box).translation.GetY(), 1e-5f) << "C# のワールド位置が C++ と違う";
		EXPECT_GT(reported.GetX(), physicsPosition.GetY() + 1e-4f) << "Transform は直前の歩の補間(落下中なら物理より上に見える)";

		sink->OnScriptDetached(reporter, StringView{ kProbe });
		world.Subsystems().Deinitialize();
		host.Shutdown();
	}

	/**
	* C# の CharacterControllerComponent.Teleport は位置と速度を一緒に決め、標準の歩行から外れる(#102)。1 回目の固定ステップで標準の歩行
	* (希望速度 +Z 4 m/s とジャンプの予約)にしておき、2 回目で (5, 0.9, 0) へ移して速度 (1, 0, 0) を与えると、30 ステップで x = 5.5 まで進み、
	* z と y は動かない。32 回目に速度を渡さない Teleport で (−5, 0.9, 0) へ移すと、そこで止まる。
	* 速度を無視する・前の速度を残す・位置を動かさない・標準の歩行が残る(Teleport が歩行の記録を消さない)、のどれでも落ちる。
	*/
	TEST(ScriptCharacterPhysicsTest, TeleportSetsPositionAndVelocity)
	{
		World world{};
		TickScheduler scheduler{};
		ScriptHost host{ world, scheduler };
		if (!host.Initialize(zen::test::ScriptTestHostDesc()))
		{
			FAIL() << "ZenManaged.dll が見つかりません(dotnet build Engine/Sources/Managed/ZenManaged)。";
		}
		world.Subsystems().Register<WorldPhysicsAttachment>(nullptr);
		ASSERT_TRUE(world.Subsystems().Initialize());
		WorldPhysicsAttachment& physics{ world.Subsystems().GetRequired<WorldPhysicsAttachment>() };
		{
			const EntityHandle floor{ world.CreateEntity("floor") };
			Entity* const entity{ world.GetEntity(floor) };
			auto* const transform{ new TransformComponent{} };
			transform->SetLocalTransform(Vector3f{ 0.0f, -0.5f, 0.0f }, Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f });
			entity->AddComponent(transform);
			auto* const collider{ new BoxColliderComponent{} };
			collider->SetHalfExtents(Vector3f{ 100.0f, 0.5f, 100.0f });
			entity->AddComponent(collider);
			world.NotifyEntityReady(floor);
			GetWorldPhysicsAttachment(world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
		}
		const EntityHandle player{ world.CreateEntity("char-player") };
		{
			Entity* const entity{ world.GetEntity(player) };
			auto* const transform{ new TransformComponent{} };
			transform->SetLocalTransform(Vector3f{ 0.0f, 1.0f, 0.0f }, Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f });
			entity->AddComponent(transform);
			entity->AddComponent(new CharacterControllerComponent{});
			world.NotifyEntityReady(player);
			GetWorldPhysicsAttachment(world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
		}
		ASSERT_TRUE(physics.SetCharacterVelocity(player, Vector3f{ 0.0f, -2.0f, 0.0f }));
		for (int32_t i{ 0 }; i < 60; ++i) { physics.Step(1.0f / 60.0f); }
		ASSERT_TRUE(physics.SetCharacterVelocity(player, Vector3f{ 0.0f, 0.0f, 0.0f }));

		physics.SetPreStepCallback([&host, &world](const float dt) { host.FixedStep(world, dt); });
		host.SetFixedStepExternallyDriven(true);
		constexpr char8_t kTeleportProbe[]{ u8"ZenManaged.SelfTest.CharacterTeleportProbeScript" };
		const std::unique_ptr<ScriptComponentSink> sink{ host.CreateSink() };
		const EntityHandle reporter{ world.CreateEntity("char-teleport-reporter") };
		world.GetEntity(reporter)->AddComponent(new TransformComponent{});
		sink->OnScriptAttached(reporter, StringView{ kTeleportProbe }, {});
		const auto stepsSeen = [&]()
		{
			return static_cast<int32_t>(world.GetEntity(reporter)->FindComponentByType<TransformComponent>()->GetLocalTranslation().GetX() + 0.5f);
		};

		constexpr float kDt{ 1.0f / 60.0f };
		for (int32_t i{ 0 }; i < 31; ++i) { physics.Step(kDt); }
		ASSERT_EQ(stepsSeen(), 31) << "前提: 固定ステップが 1 回の Step ごとに 1 回";
		WorldPhysicsAttachment::CharacterState moving{};
		ASSERT_TRUE(physics.TryGetCharacterState(player, moving));
		EXPECT_NEAR(moving.position.GetX(), 5.5f, 0.02f) << "Teleport の位置か速度が効いていない";
		EXPECT_NEAR(moving.position.GetZ(), 0.0f, 0.01f) << "Teleport の後も標準の歩行の希望速度が残っている";
		EXPECT_NEAR(moving.position.GetY(), 0.9f, 0.05f) << "Teleport の後も標準の歩行のジャンプ・重力が残っている";

		for (int32_t i{ 0 }; i < 10; ++i) { physics.Step(kDt); } // 32 回目で速度を渡さない Teleport
		WorldPhysicsAttachment::CharacterState stopped{};
		ASSERT_TRUE(physics.TryGetCharacterState(player, stopped));
		EXPECT_NEAR(stopped.position.GetX(), -5.0f, 0.01f) << "速度を渡さない Teleport が止めていない(前の速度が残った)";

		sink->OnScriptDetached(reporter, StringView{ kTeleportProbe });
		physics.SetPreStepCallback({});
		host.SetFixedStepExternallyDriven(false);
		world.Subsystems().Deinitialize();
		host.Shutdown();
	}
}
