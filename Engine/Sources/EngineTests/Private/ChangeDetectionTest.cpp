#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Entity/EntityId.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Components/PointLightComponent.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <vector>

// 変更検出(change tick)の検証: セッターの MarkChanged が World の「今フレームの変更 Entity リスト」へ
// 積み、フレーム内は tick 比較で dedup される。消費者(binder の flush 相当)は TakeChangedEntities で
// リストを引き取った直後に AdvanceChangeTick する——その後のマークは次回の引き取りで必ず拾われる。
namespace
{
	using namespace zen;

	// 変更リスト内に id が何回現れるか(World 側の dedup は「連続重複のみ」の簡易版なので個数で見る)。
	[[nodiscard]] size_t CountInList(const std::vector<EntityId>& list, const EntityId id)
	{
		return static_cast<size_t>(std::count(list.begin(), list.end(), id));
	}

	TEST(ChangeDetectionTest, SetterMarksOwnerEntityOnce)
	{
		World world{};
		const EntityId id{ world.CreateEntity("mover") };
		auto* transform{ new TransformComponent() };
		world.GetEntity(id)->AddComponent(transform);

		// AddComponent 自体が 1 回積む。リストを引き取ってクリーンな状態から始める。
		std::vector<EntityId> drained{};
		world.TakeChangedEntities(drained);
		world.AdvanceChangeTick();
		EXPECT_EQ(CountInList(drained, id), 1u);
		EXPECT_TRUE(world.ChangedEntities().empty());

		// 同一フレーム(同一 tick)内の再マークは dedup: 何度書いても Entity は 1 回だけ載る。
		transform->SetLocalTransform(Vector3f{ 1.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		transform->SetLocalTransform(Vector3f{ 2.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		transform->SetLocalTransform(Vector3f{ 3.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		EXPECT_EQ(CountInList(world.ChangedEntities(), id), 1u);
		EXPECT_EQ(transform->GetChangedTick(), world.CurrentChangeTick());
	}

	TEST(ChangeDetectionTest, TakeClearsListAndAdvanceReopensDedup)
	{
		World world{};
		const EntityId id{ world.CreateEntity("mover") };
		auto* transform{ new TransformComponent() };
		world.GetEntity(id)->AddComponent(transform);

		// flush 相当: 引き取り(リストは空になる)→ tick 前進。
		std::vector<EntityId> frame1{};
		world.TakeChangedEntities(frame1);
		world.AdvanceChangeTick();
		EXPECT_EQ(CountInList(frame1, id), 1u);
		EXPECT_TRUE(world.ChangedEntities().empty());

		// 前進後のマーク(=次フレームの変更)は再び積まれる(取り零しなし)。
		transform->SetLocalTransform(Vector3f{ 5.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		std::vector<EntityId> frame2{};
		world.TakeChangedEntities(frame2);
		world.AdvanceChangeTick();
		EXPECT_EQ(CountInList(frame2, id), 1u);

		// 変更が無いフレームは空のまま。
		std::vector<EntityId> frame3{};
		world.TakeChangedEntities(frame3);
		world.AdvanceChangeTick();
		EXPECT_TRUE(frame3.empty());
	}

	TEST(ChangeDetectionTest, DistinctComponentsOfSameEntityDedupToOneEntry)
	{
		World world{};
		const EntityId id{ world.CreateEntity("lit") };
		Entity* entity{ world.GetEntity(id) };
		auto* light{ new PointLightComponent() }; // RequireComponent=Transform が先に自動追加される
		entity->AddComponent(light);
		TransformComponent* transform{ entity->FindComponentByType<TransformComponent>() };
		ASSERT_NE(transform, nullptr);

		std::vector<EntityId> drained{};
		world.TakeChangedEntities(drained);
		world.AdvanceChangeTick();

		// 別コンポーネントのマークでも所有 Entity は同じ=連続 push は World 側の簡易 dedup で 1 回に畳まれる。
		transform->SetLocalTransform(Vector3f{ 1.0f, 2.0f, 3.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		light->SetIntensity(123.0f);
		EXPECT_EQ(CountInList(world.ChangedEntities(), id), 1u);
	}

	TEST(ChangeDetectionTest, SetParentMarksChildForSubtreeResync)
	{
		World world{};
		const EntityId parent{ world.CreateEntity("parent") };
		const EntityId child{ world.CreateEntity("child") };

		std::vector<EntityId> drained{};
		world.TakeChangedEntities(drained);
		world.AdvanceChangeTick();

		// 親替えは world transform(階層合成)を変える=構造変更として子がリストへ載る
		// (子孫への伝播は消費側 SyncEntity のサブツリー再帰が担保する)。
		ASSERT_TRUE(world.SetParent(child, parent));
		EXPECT_EQ(CountInList(world.ChangedEntities(), child), 1u);

		// 循環(親を自分の子孫へ)は拒否され、リストにも積まれない。
		std::vector<EntityId> afterReparent{};
		world.TakeChangedEntities(afterReparent);
		world.AdvanceChangeTick();
		EXPECT_FALSE(world.SetParent(parent, child));
		EXPECT_TRUE(world.ChangedEntities().empty());
	}

	TEST(ChangeDetectionTest, DestroyComponentMarksEntity)
	{
		World world{};
		const EntityId id{ world.CreateEntity("holder") };
		auto* transform{ new TransformComponent() };
		world.GetEntity(id)->AddComponent(transform);

		std::vector<EntityId> drained{};
		world.TakeChangedEntities(drained);
		world.AdvanceChangeTick();

		// 破棄も「変更」(消費側の SyncEntity diff が binding 索引の残滓を掃除する)。
		world.GetEntity(id)->DestroyComponent(transform->GetComponentID());
		EXPECT_EQ(CountInList(world.ChangedEntities(), id), 1u);
	}

	TEST(ChangeDetectionTest, StandaloneComponentMarkIsNoop)
	{
		// World 未所属(単体構築)のコンポーネントは MarkChanged が no-op(クラッシュしない)。
		Entity entity{};
		auto* transform{ new TransformComponent() };
		entity.AddComponent(transform);
		transform->SetLocalTransform(Vector3f{ 1.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		EXPECT_EQ(transform->GetChangedTick(), 0u); // マークされていない(tick 0 のまま)
	}
}
