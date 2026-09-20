#include <ZnPhysicsIntegration/WorldQueryAttachment.h>
#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <gtest/gtest.h>

// World ⇄ ボディ無し空間クエリ(WorldQueryAttachment)のヘッドレス統合テスト。
// エディタ world と同じく NotifyEntityReady を発火しない経路(走査で拾う)を検証する。
namespace zen
{
	namespace
	{
		constexpr float kTol{ 1.0e-3f };
		const Vector3f kDown{ 0.0f, -1.0f, 0.0f };

		/** TransformComponent + BoxCollider を持つ entity。完成通知はしない(エディタ SceneSync と同じ)。 */
		EntityHandle SpawnBox(World& world, const Vector3f& position, const Vector3f& halfExtents, const Vector3f& scale)
		{
			const EntityHandle id{ world.CreateEntity("Box") };
			Entity* entity{ world.GetEntity(id) };
			auto* transform{ new TransformComponent{} };
			transform->SetLocalTransform(position, Quaternion::Identity, scale);
			entity->AddComponent(transform);
			auto* collider{ new BoxColliderComponent{} };
			collider->SetHalfExtents(halfExtents);
			entity->AddComponent(collider);
			return id;
		}

		struct Fixture final
		{
			World world{};
			WorldQueryAttachment* query{ nullptr };

			Fixture()
			{
				world.Subsystems().Register<WorldPhysicsAttachment>(nullptr);
				world.Subsystems().Register<WorldQueryAttachment>(nullptr);
				EXPECT_TRUE(world.Subsystems().Initialize());
				query = &world.Subsystems().GetRequired<WorldQueryAttachment>();
			}
			~Fixture()
			{
				world.Subsystems().Deinitialize();
			}
		};
	}

	TEST(WorldQueryAttachmentTest, LazyScanBindsAndFollowsTransform)
	{
		Fixture f{};
		const EntityHandle floor{ SpawnBox(f.world, Vector3f{ 0.0f, -0.5f, 0.0f }, Vector3f{ 5.0f, 0.5f, 5.0f },
			Vector3f{ 1.0f, 1.0f, 1.0f }) };
		EXPECT_EQ(f.query->BindingCount(), 0u); // 完成通知無し=クエリまで何も作らない

		PhysicsQueryHit hit{};
		ASSERT_TRUE(f.query->CastRay(Vector3f{ 0.0f, 10.0f, 0.0f }, kDown, 100.0f, PhysicsQueryFilter{}, hit));
		EXPECT_EQ(f.query->BindingCount(), 1u);
		EXPECT_EQ(f.query->PendingCount(), 0u);
		EXPECT_NEAR(hit.position.GetY(), 0.0f, kTol);
		EXPECT_EQ(hit.userId, static_cast<uint64_t>(floor));

		// 平行移動 → 追従(作り直しではなく姿勢更新)。
		f.world.GetEntity(floor)->FindComponentByType<TransformComponent>()->SetLocalTransform(
			Vector3f{ 0.0f, 1.5f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		ASSERT_TRUE(f.query->CastRay(Vector3f{ 0.0f, 10.0f, 0.0f }, kDown, 100.0f, PhysicsQueryFilter{}, hit));
		EXPECT_NEAR(hit.position.GetY(), 2.0f, kTol);

		// スケール変更 → プリミティブは寸法焼き込みなので作り直しで追従(上面 = 1.5 + 0.5*4 = 3.5)。
		f.world.GetEntity(floor)->FindComponentByType<TransformComponent>()->SetLocalTransform(
			Vector3f{ 0.0f, 1.5f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 4.0f, 1.0f });
		ASSERT_TRUE(f.query->CastRay(Vector3f{ 0.0f, 10.0f, 0.0f }, kDown, 100.0f, PhysicsQueryFilter{}, hit));
		EXPECT_NEAR(hit.position.GetY(), 3.5f, kTol);
		EXPECT_EQ(f.query->BindingCount(), 1u);
	}

	TEST(WorldQueryAttachmentTest, VisibilityLayersExcludeAndDestroy)
	{
		Fixture f{};
		const EntityHandle floor{ SpawnBox(f.world, Vector3f{ 0.0f, -0.5f, 0.0f }, Vector3f{ 5.0f, 0.5f, 5.0f },
			Vector3f{ 1.0f, 1.0f, 1.0f }) };
		const EntityHandle desk{ SpawnBox(f.world, Vector3f{ 0.0f, 2.5f, 0.0f }, Vector3f{ 1.0f, 0.5f, 1.0f },
			Vector3f{ 1.0f, 1.0f, 1.0f }) };

		PhysicsQueryFilter visibleOnly{};
		visibleOnly.layerMask = WorldQueryAttachment::kLayerVisible;
		PhysicsQueryHit hit{};
		ASSERT_TRUE(f.query->CastRay(Vector3f{ 0.0f, 10.0f, 0.0f }, kDown, 100.0f, visibleOnly, hit));
		EXPECT_EQ(hit.userId, static_cast<uint64_t>(desk));

		// 台を非表示 → 表示レイヤのみでは床に届く。全レイヤなら台に当たる。
		f.world.SetVisible(desk, false);
		ASSERT_TRUE(f.query->CastRay(Vector3f{ 0.0f, 10.0f, 0.0f }, kDown, 100.0f, visibleOnly, hit));
		EXPECT_EQ(hit.userId, static_cast<uint64_t>(floor));
		ASSERT_TRUE(f.query->CastRay(Vector3f{ 0.0f, 10.0f, 0.0f }, kDown, 100.0f, PhysicsQueryFilter{}, hit));
		EXPECT_EQ(hit.userId, static_cast<uint64_t>(desk));
		f.world.SetVisible(desk, true);

		// 除外フィルタ(選択物を床候補から外す用途)。
		const uint64_t excluded[]{ static_cast<uint64_t>(desk) };
		PhysicsQueryFilter excludeDesk{};
		excludeDesk.excludeUserIds = Span<const uint64_t>{ excluded, 1 };
		ASSERT_TRUE(f.query->CastRay(Vector3f{ 0.0f, 10.0f, 0.0f }, kDown, 100.0f, excludeDesk, hit));
		EXPECT_EQ(hit.userId, static_cast<uint64_t>(floor));

		// 破棄 → observer で即時に外れ、走査でも復活しない。
		f.world.DestroyEntity(desk);
		f.world.FlushPendingDestroys(); // 同期点(破棄は遅延。テストは World の所有者として明示する)
		ASSERT_TRUE(f.query->CastRay(Vector3f{ 0.0f, 10.0f, 0.0f }, kDown, 100.0f, PhysicsQueryFilter{}, hit));
		EXPECT_EQ(hit.userId, static_cast<uint64_t>(floor));
		EXPECT_EQ(f.query->BindingCount(), 1u);

		// 箱スイープも同じ経路で答える(半辺 0.5 の箱が床上面 0 に着く)。
		ASSERT_TRUE(f.query->CastBox(Vector3f{ 0.5f, 0.5f, 0.5f }, Vector3f{ 0.0f, 5.0f, 0.0f }, Quaternion::Identity,
			kDown, 10.0f, PhysicsQueryFilter{}, hit));
		EXPECT_NEAR(hit.position.GetY(), 0.0f, 1.0e-2f);
	}
}
