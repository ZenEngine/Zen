#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnEngine/Components/RigidBodyComponent.h>
#include <ZnEngine/Components/CharacterControllerComponent.h>
#include <gtest/gtest.h>

// World ⇄ 物理の結線(WorldPhysicsAttachment)のヘッドレス統合テスト。
// tick scheduler は使わず Step() を直接駆動する。
namespace zen
{
	namespace
	{
		/** TransformComponent + BoxCollider(+ 任意で RigidBody)を持つルートエンティティを作って完成通知する。 */
		EntityId SpawnBoxEntity(World& world, const Vector3f& position, const Vector3f& halfExtents,
			bool dynamic)
		{
			const EntityId id{ world.CreateEntity(dynamic ? "DynamicBox" : "StaticBox") };
			Entity* entity{ world.GetEntity(id) };
			auto* transform{ new TransformComponent{} };
			transform->SetLocalTransform(position, Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f },
				Vector3f{ 1.0f, 1.0f, 1.0f });
			entity->AddComponent(transform);
			auto* collider{ new BoxColliderComponent{} };
			collider->SetHalfExtents(halfExtents);
			entity->AddComponent(collider);
			if (dynamic)
			{
				auto* rigidBody{ new RigidBodyComponent{} };
				rigidBody->SetMotionType(PhysicsBodyMotion::Dynamic);
				entity->AddComponent(rigidBody);
			}
			world.NotifyEntityReady(id);
			return id;
		}
	}

	TEST(WorldPhysicsAttachmentTest, DynamicBoxFallsAndWritesBackTransform)
	{
		World world{};
		{
			WorldPhysicsAttachment& physics{ world.AttachWorldSubsystem(
				std::make_unique<WorldPhysicsAttachment>(world, nullptr)) };

			// 床(静的・上面 y=0)と、高さ 3m の動的箱。
			(void)SpawnBoxEntity(world, Vector3f{ 0.0f, -1.0f, 0.0f }, Vector3f{ 50.0f, 1.0f, 50.0f }, false);
			const EntityId box{ SpawnBoxEntity(world, Vector3f{ 0.0f, 3.0f, 0.0f },
				Vector3f{ 0.5f, 0.5f, 0.5f }, true) };
			EXPECT_EQ(physics.BindingCount(), 2u);

			int movedCount{ 0 };
			physics.SetEntityMovedCallback([&movedCount](EntityId) { ++movedCount; });

			// 3 秒ぶん(60Hz 固定ステップを 1/60 可変 dt で駆動)。
			for (int i = 0; i < 180; ++i)
			{
				physics.Step(1.0f / 60.0f);
			}

			// TransformComponent へ書き戻されている(半辺 0.5 → 静止 y ≈ 0.5)。
			const TransformComponent* transform{
				world.GetEntity(box)->FindComponentByType<TransformComponent>() };
			EXPECT_NEAR(transform->GetLocalTranslation().GetY(), 0.5f, 0.05f);
			EXPECT_GT(movedCount, 0);

			// エンティティ破棄 → 剛体も消える(WorldObserver 経由の自動後始末)。
			world.DestroyEntity(box);
			EXPECT_EQ(physics.BindingCount(), 1u);
			EXPECT_EQ(physics.Physics().BodyCount(), 1u);

			world.DetachWorldSubsystem<WorldPhysicsAttachment>();
		}
	}

	TEST(WorldPhysicsAttachmentTest, ColliderOnlyEntityIsStatic)
	{
		World world{};
		WorldPhysicsAttachment& physics{ world.AttachWorldSubsystem(
			std::make_unique<WorldPhysicsAttachment>(world, nullptr)) };

		const EntityId block{ SpawnBoxEntity(world, Vector3f{ 0.0f, 5.0f, 0.0f },
			Vector3f{ 1.0f, 1.0f, 1.0f }, false) };
		EXPECT_EQ(physics.BindingCount(), 1u);

		for (int i = 0; i < 60; ++i)
		{
			physics.Step(1.0f / 60.0f);
		}
		// Static は落ちない(transform も書き戻されない)。
		const TransformComponent* transform{
			world.GetEntity(block)->FindComponentByType<TransformComponent>() };
		EXPECT_FLOAT_EQ(transform->GetLocalTranslation().GetY(), 5.0f);

		world.DetachWorldSubsystem<WorldPhysicsAttachment>();
	}

	TEST(WorldPhysicsAttachmentTest, CharacterWalksJumpsAndWritesBackTransform)
	{
		World world{};
		WorldPhysicsAttachment& physics{ world.AttachWorldSubsystem(
			std::make_unique<WorldPhysicsAttachment>(world, nullptr)) };

		// 床 + キャラクター(カプセル中心 y=1 でスポーン → 0.9 で接地)。
		(void)SpawnBoxEntity(world, Vector3f{ 0.0f, -1.0f, 0.0f }, Vector3f{ 50.0f, 1.0f, 50.0f }, false);
		const EntityId player{ world.CreateEntity("Player") };
		{
			Entity* entity{ world.GetEntity(player) };
			auto* transform{ new TransformComponent{} };
			transform->SetLocalTransform(Vector3f{ 0.0f, 1.0f, 0.0f },
				Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f });
			entity->AddComponent(transform);
			entity->AddComponent(new CharacterControllerComponent{});
			world.NotifyEntityReady(player);
		}
		EXPECT_EQ(physics.CharacterCount(), 1u);

		// 着地 → 前進 1 秒(2 m/s)。
		for (int i = 0; i < 60; ++i) { physics.Step(1.0f / 60.0f); }
		ASSERT_TRUE(physics.SetCharacterMoveVelocity(player, Vector3f{ 2.0f, 0.0f, 0.0f }));
		for (int i = 0; i < 60; ++i) { physics.Step(1.0f / 60.0f); }

		const TransformComponent* transform{
			world.GetEntity(player)->FindComponentByType<TransformComponent>() };
		EXPECT_NEAR(transform->GetLocalTranslation().GetX(), 2.0f, 0.15f);
		EXPECT_NEAR(transform->GetLocalTranslation().GetY(), 0.9f, 0.05f);
		PhysicsGroundState ground{};
		ASSERT_TRUE(physics.TryGetCharacterGroundState(player, ground));
		EXPECT_EQ(ground, PhysicsGroundState::OnGround);

		// ジャンプ → 空中 → 着地。
		ASSERT_TRUE(physics.SetCharacterMoveVelocity(player, Vector3f{ 0.0f, 0.0f, 0.0f }));
		ASSERT_TRUE(physics.RequestCharacterJump(player, 5.0f));
		for (int i = 0; i < 10; ++i) { physics.Step(1.0f / 60.0f); }
		ASSERT_TRUE(physics.TryGetCharacterGroundState(player, ground));
		EXPECT_EQ(ground, PhysicsGroundState::InAir);
		EXPECT_GT(world.GetEntity(player)->FindComponentByType<TransformComponent>()
			->GetLocalTranslation().GetY(), 1.0f);
		for (int i = 0; i < 120; ++i) { physics.Step(1.0f / 60.0f); }
		ASSERT_TRUE(physics.TryGetCharacterGroundState(player, ground));
		EXPECT_EQ(ground, PhysicsGroundState::OnGround);

		// 破棄でキャラクターも消える。
		world.DestroyEntity(player);
		EXPECT_EQ(physics.CharacterCount(), 0u);

		world.DetachWorldSubsystem<WorldPhysicsAttachment>();
	}

	TEST(WorldPhysicsAttachmentTest, RaycastHitsBoundEntity)
	{
		World world{};
		WorldPhysicsAttachment& physics{ world.AttachWorldSubsystem(
			std::make_unique<WorldPhysicsAttachment>(world, nullptr)) };

		(void)SpawnBoxEntity(world, Vector3f{ 0.0f, -1.0f, 0.0f }, Vector3f{ 50.0f, 1.0f, 50.0f }, false);

		PhysicsRayHit hit{};
		ASSERT_TRUE(physics.Physics().CastRay(
			Vector3f{ 0.0f, 10.0f, 0.0f }, Vector3f{ 0.0f, -1.0f, 0.0f }, 100.0f, hit));
		EXPECT_NEAR(hit.position.GetY(), 0.0f, 0.01f);

		world.DetachWorldSubsystem<WorldPhysicsAttachment>();
	}
}
