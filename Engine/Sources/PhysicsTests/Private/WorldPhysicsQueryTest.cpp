// World 単位の条件付きレイ / 箱スイープ(WorldPhysicsAttachment::CastRay / CastBox。Collision.md §3-8)。
// 編集中も静的ボディは立っている前提で、エディタの床スナップ・配置・川の障害物・C# の QueryCast* が頼る意味論を固定する:
//  - surfaces = 面の意味論(壁にめり込んだ点から落としても壁で止まらず床に当たる)。false なら Jolt の既定(中からは fraction 0)
//  - includeVisible / includeHidden = 結線元 Entity の表示状態で選ぶ
//  - excludeEntities = 結線元 Entity で除外(選択と子孫など)
//  - CastBox = 箱のスイープ(最近傍)
//  - ヒットの entity = 結線元
#include <ZnPhysics/PhysicsTypes.h>
#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

namespace zen::test
{
	namespace
	{
		const Vector3f kDown{ 0.0f, -1.0f, 0.0f };

		struct QueryWorld final
		{
			World world{};
			WorldPhysicsAttachment* physics{ nullptr };
			EntityHandle floor{};
			EntityHandle wall{};

			QueryWorld()
			{
				world.Subsystems().Register<WorldPhysicsAttachment>(nullptr); // tick 無し = 手動
				(void)world.Subsystems().Initialize();
				physics = &world.Subsystems().GetRequired<WorldPhysicsAttachment>();
				floor = Spawn("floor", Vector3f{ 0.0f, -1.0f, 0.0f }, Vector3f{ 50.0f, 1.0f, 50.0f }); // 上面 y = 0
				wall = Spawn("wall", Vector3f{ 0.0f, 2.0f, 0.0f }, Vector3f{ 3.0f, 2.0f, 3.0f });     // y 0..4 の箱
			}
			~QueryWorld() { world.Subsystems().Deinitialize(); }

			EntityHandle Spawn(const char* name, const Vector3f& position, const Vector3f& halfExtents)
			{
				const EntityHandle id{ world.CreateEntity(name) };
				Entity* const entity{ world.GetEntity(id) };
				auto* const transform{ new TransformComponent{} };
				transform->SetLocalTransform(position, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
				entity->AddComponent(transform);
				auto* const collider{ new BoxColliderComponent{} };
				collider->SetHalfExtents(halfExtents);
				entity->AddComponent(collider);
				world.NotifyEntityReady(id);
				physics->SyncBindings();
				return id;
			}
		};
	}

	// 壁の中(y = 1)から真下へ: 面の意味論なら壁を抜けて床(y = 0)、Jolt の既定なら壁の中で fraction 0。
	TEST(WorldPhysicsQueryTest, SurfacesSemanticsPassThroughEnclosingBody)
	{
		QueryWorld w{};
		WorldPhysicsAttachment::QueryHit hit{};
		const WorldPhysicsAttachment::QueryFilter surfaces{ .surfaces = true };
		ASSERT_TRUE(w.physics->CastRay(Vector3f{ 0.0f, 1.0f, 0.0f }, kDown, 10.0f, surfaces, hit));
		EXPECT_EQ(hit.entity, w.floor);
		EXPECT_NEAR(hit.position.GetY(), 0.0f, 0.01f);
		EXPECT_NEAR(hit.normal.GetY(), 1.0f, 0.01f);
		EXPECT_NEAR(hit.fraction, 0.1f, 0.005f);

		const WorldPhysicsAttachment::QueryFilter solid{ .surfaces = false };
		ASSERT_TRUE(w.physics->CastRay(Vector3f{ 0.0f, 1.0f, 0.0f }, kDown, 10.0f, solid, hit));
		EXPECT_EQ(hit.entity, w.wall);
		EXPECT_NEAR(hit.fraction, 0.0f, 1.0e-4f);
	}

	// 非表示にした壁は includeHidden = false で候補から外れ、includeVisible = false なら逆に壁だけが候補になる。
	TEST(WorldPhysicsQueryTest, VisibilityLayersSelectBodiesByOwnerVisibility)
	{
		QueryWorld w{};
		w.world.SetVisible(w.wall, false);
		WorldPhysicsAttachment::QueryHit hit{};
		const WorldPhysicsAttachment::QueryFilter visibleOnly{ .includeVisible = true, .includeHidden = false };
		ASSERT_TRUE(w.physics->CastRay(Vector3f{ 0.0f, 10.0f, 0.0f }, kDown, 100.0f, visibleOnly, hit));
		EXPECT_EQ(hit.entity, w.floor);
		EXPECT_NEAR(hit.position.GetY(), 0.0f, 0.01f);

		const WorldPhysicsAttachment::QueryFilter hiddenOnly{ .includeVisible = false, .includeHidden = true };
		ASSERT_TRUE(w.physics->CastRay(Vector3f{ 0.0f, 10.0f, 0.0f }, kDown, 100.0f, hiddenOnly, hit));
		EXPECT_EQ(hit.entity, w.wall);
		EXPECT_NEAR(hit.position.GetY(), 4.0f, 0.01f);

		// 両方 true = 表示状態を見ない(壁の上面)。
		ASSERT_TRUE(w.physics->CastRay(Vector3f{ 0.0f, 10.0f, 0.0f }, kDown, 100.0f, WorldPhysicsAttachment::QueryFilter{}, hit));
		EXPECT_EQ(hit.entity, w.wall);

		// 表示に戻せば visibleOnly でも壁。
		w.world.SetVisible(w.wall, true);
		ASSERT_TRUE(w.physics->CastRay(Vector3f{ 0.0f, 10.0f, 0.0f }, kDown, 100.0f, visibleOnly, hit));
		EXPECT_EQ(hit.entity, w.wall);
	}

	// 除外した Entity のボディは候補にならない(床スナップの「選択と子孫を除く」)。
	TEST(WorldPhysicsQueryTest, ExcludedEntitiesAreSkipped)
	{
		QueryWorld w{};
		const std::vector<uint64_t> excluded{ static_cast<uint64_t>(w.wall) };
		const WorldPhysicsAttachment::QueryFilter filter{ .excludeEntities = Span<const uint64_t>{ excluded.data(), excluded.size() } };
		WorldPhysicsAttachment::QueryHit hit{};
		ASSERT_TRUE(w.physics->CastRay(Vector3f{ 0.0f, 10.0f, 0.0f }, kDown, 100.0f, filter, hit));
		EXPECT_EQ(hit.entity, w.floor);
		EXPECT_NEAR(hit.position.GetY(), 0.0f, 0.01f);

		// 壁も床も除外 = 当たらない。
		const std::vector<uint64_t> both{ static_cast<uint64_t>(w.wall), static_cast<uint64_t>(w.floor) };
		const WorldPhysicsAttachment::QueryFilter none{ .excludeEntities = Span<const uint64_t>{ both.data(), both.size() } };
		EXPECT_FALSE(w.physics->CastRay(Vector3f{ 0.0f, 10.0f, 0.0f }, kDown, 100.0f, none, hit));
	}

	// 箱のスイープ: 半辺 0.5 の箱を y = 5 から 10 m 落とすと床の上面(y = 0)で止まる = fraction 0.45。壁の無い x = 10 で。
	TEST(WorldPhysicsQueryTest, CastBoxStopsOnFloor)
	{
		QueryWorld w{};
		WorldPhysicsAttachment::QueryHit hit{};
		ASSERT_TRUE(w.physics->CastBox(Vector3f{ 0.5f, 0.5f, 0.5f }, Vector3f{ 10.0f, 5.0f, 0.0f }, Quaternion::Identity, kDown, 10.0f,
			WorldPhysicsAttachment::QueryFilter{}, hit));
		EXPECT_EQ(hit.entity, w.floor);
		EXPECT_NEAR(hit.fraction, 0.45f, 0.02f);
		EXPECT_NEAR(hit.position.GetY(), 0.0f, 0.05f);
		EXPECT_NEAR(hit.normal.GetY(), 1.0f, 0.05f);

		// 除外は箱にも効く(床を除くと何にも当たらない)。
		const std::vector<uint64_t> excluded{ static_cast<uint64_t>(w.floor) };
		const WorldPhysicsAttachment::QueryFilter filter{ .excludeEntities = Span<const uint64_t>{ excluded.data(), excluded.size() } };
		EXPECT_FALSE(w.physics->CastBox(Vector3f{ 0.5f, 0.5f, 0.5f }, Vector3f{ 10.0f, 5.0f, 0.0f }, Quaternion::Identity, kDown, 10.0f,
			filter, hit));
	}

	// 当たらない条件: 距離 0 以下・届かない距離。
	TEST(WorldPhysicsQueryTest, NoHitWhenOutOfRange)
	{
		QueryWorld w{};
		WorldPhysicsAttachment::QueryHit hit{};
		EXPECT_FALSE(w.physics->CastRay(Vector3f{ 10.0f, 10.0f, 0.0f }, kDown, 5.0f, WorldPhysicsAttachment::QueryFilter{}, hit));
		EXPECT_FALSE(w.physics->CastRay(Vector3f{ 10.0f, 10.0f, 0.0f }, kDown, 0.0f, WorldPhysicsAttachment::QueryFilter{}, hit));
	}
}
