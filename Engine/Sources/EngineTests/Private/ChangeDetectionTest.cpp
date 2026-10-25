#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/ChangeSink.h>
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
	[[nodiscard]] size_t CountInList(const std::vector<EntityHandle>& list, const EntityHandle id)
	{
		return static_cast<size_t>(std::count(list.begin(), list.end(), id));
	}

	TEST(ChangeDetectionTest, SetterMarksOwnerEntityOnce)
	{
		World world{};
		const EntityHandle id{ world.CreateEntity("mover") };
		auto* transform{ new TransformComponent() };
		world.GetEntity(id)->AddComponent(transform);

		// AddComponent 自体が 1 回積む。リストを引き取ってクリーンな状態から始める。
		std::vector<EntityHandle> drained{};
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
		const EntityHandle id{ world.CreateEntity("mover") };
		auto* transform{ new TransformComponent() };
		world.GetEntity(id)->AddComponent(transform);

		// flush 相当: 引き取り(リストは空になる)→ tick 前進。
		std::vector<EntityHandle> frame1{};
		world.TakeChangedEntities(frame1);
		world.AdvanceChangeTick();
		EXPECT_EQ(CountInList(frame1, id), 1u);
		EXPECT_TRUE(world.ChangedEntities().empty());

		// 前進後のマーク(=次フレームの変更)は再び積まれる(取り零しなし)。
		transform->SetLocalTransform(Vector3f{ 5.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		std::vector<EntityHandle> frame2{};
		world.TakeChangedEntities(frame2);
		world.AdvanceChangeTick();
		EXPECT_EQ(CountInList(frame2, id), 1u);

		// 変更が無いフレームは空のまま。
		std::vector<EntityHandle> frame3{};
		world.TakeChangedEntities(frame3);
		world.AdvanceChangeTick();
		EXPECT_TRUE(frame3.empty());
	}

	TEST(ChangeDetectionTest, DistinctComponentsOfSameEntityDedupToOneEntry)
	{
		World world{};
		const EntityHandle id{ world.CreateEntity("lit") };
		Entity* entity{ world.GetEntity(id) };
		auto* light{ new PointLightComponent() }; // RequireComponent=Transform が先に自動追加される
		entity->AddComponent(light);
		TransformComponent* transform{ entity->FindComponentByType<TransformComponent>() };
		ASSERT_NE(transform, nullptr);

		std::vector<EntityHandle> drained{};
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
		const EntityHandle parent{ world.CreateEntity("parent") };
		const EntityHandle child{ world.CreateEntity("child") };

		std::vector<EntityHandle> drained{};
		world.TakeChangedEntities(drained);
		world.AdvanceChangeTick();

		// 親替えは world transform(階層合成)を変える=構造変更として子がリストへ載る
		// (子孫への伝播は消費側 SyncEntity のサブツリー再帰が担保する)。
		ASSERT_TRUE(world.SetParent(child, parent));
		EXPECT_EQ(CountInList(world.ChangedEntities(), child), 1u);

		// 循環(親を自分の子孫へ)は拒否され、リストにも積まれない。
		std::vector<EntityHandle> afterReparent{};
		world.TakeChangedEntities(afterReparent);
		world.AdvanceChangeTick();
		EXPECT_FALSE(world.SetParent(parent, child));
		EXPECT_TRUE(world.ChangedEntities().empty());
	}

	TEST(ChangeDetectionTest, DestroyComponentMarksEntity)
	{
		World world{};
		const EntityHandle id{ world.CreateEntity("holder") };
		auto* transform{ new TransformComponent() };
		world.GetEntity(id)->AddComponent(transform);

		std::vector<EntityHandle> drained{};
		world.TakeChangedEntities(drained);
		world.AdvanceChangeTick();

		// 破棄も「変更」(消費側の SyncEntity diff が binding 索引の残滓を掃除する)。
		world.GetEntity(id)->DestroyComponent(transform->GetComponentHandle());
		world.FlushPendingDestroys(); // 同期点(破棄は遅延。テストは World の所有者として明示する)
		EXPECT_EQ(CountInList(world.ChangedEntities(), id), 1u);
	}

	// 伝播範囲(ChangePropagation): 変更リストは「全変更」と「子孫まで再導出が要るもの」の 2 本で、
	// 後者に載った entity だけを消費側(binder)がサブツリー再帰する。子孫の world transform は
	// 親チェーンの TransformComponent だけで決まるので、component に閉じた値は前者にしか載らない。
	TEST(ChangeDetectionTest, LeafComponentChangeDoesNotRequestSubtreeResync)
	{
		World world{};
		const EntityHandle id{ world.CreateEntity("lit") };
		auto* transform{ new TransformComponent() };
		auto* light{ new PointLightComponent() };
		world.GetEntity(id)->AddComponent(transform);
		world.GetEntity(id)->AddComponent(light);

		std::vector<EntityHandle> drained{};
		world.TakeChangedEntities(drained); // 1 引数版は Subtree 側も一緒に空にする
		world.AdvanceChangeTick();
		ASSERT_TRUE(world.SubtreeChangedEntities().empty());

		// ライトの強度は子孫に影響しない = 全変更にだけ載る。
		light->SetIntensity(42.0f);
		EXPECT_EQ(CountInList(world.ChangedEntities(), id), 1u);
		EXPECT_EQ(CountInList(world.SubtreeChangedEntities(), id), 0u);

		world.TakeChangedEntities(drained);
		world.AdvanceChangeTick();

		// local transform は子孫の world transform を変える = 両方に載る。
		transform->SetLocalTransform(Vector3f{ 1.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		EXPECT_EQ(CountInList(world.ChangedEntities(), id), 1u);
		EXPECT_EQ(CountInList(world.SubtreeChangedEntities(), id), 1u);
	}

	// component を特定できない構造変更は安全側(Subtree)へ倒す。
	TEST(ChangeDetectionTest, StructuralChangeRequestsSubtreeResync)
	{
		World world{};
		const EntityHandle parent{ world.CreateEntity("parent") };
		const EntityHandle child{ world.CreateEntity("child") };

		std::vector<EntityHandle> drained{};
		world.TakeChangedEntities(drained);
		world.AdvanceChangeTick();

		ASSERT_TRUE(world.SetParent(child, parent));
		EXPECT_EQ(CountInList(world.SubtreeChangedEntities(), child), 1u);

		// 2 引数版は両リストを同時に引き取る(binder の経路)。
		std::vector<EntityHandle> all{};
		std::vector<EntityHandle> subtree{};
		world.TakeChangedEntities(all, subtree);
		EXPECT_EQ(CountInList(all, child), 1u);
		EXPECT_EQ(CountInList(subtree, child), 1u);
		EXPECT_TRUE(world.ChangedEntities().empty());
		EXPECT_TRUE(world.SubtreeChangedEntities().empty());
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

	// ----- 変更の多消費者化(ChangeSink。Docs/Design/ComponentBinding.md R3 / §3 / §5)-----
	// World は sink ごとに未消費の表を持つ。dedup は表の単位(消費した sink へは同じ tick でも再び入る)。
	// 変更の種類(ChangeKind)は OR、伝播範囲(subtree)は Kind と独立。

	struct TestSink final : ChangeSink {};

	[[nodiscard]] const EntityChangeRecord* FindRecord(const std::vector<EntityChangeRecord>& records, const EntityHandle id)
	{
		for (const EntityChangeRecord& record : records)
		{
			if (record.entity == id)
			{
				return &record;
			}
		}
		return nullptr;
	}

	/** 2 つの sink が同じ変更を両方受ける。A が引き取っても B の表は残る。解除後は届かない。 */
	TEST(WorldChangeSinkTest, EachSinkReceivesChangesIndependently)
	{
		World world{};
		TestSink a{};
		TestSink b{};
		world.SubscribeChanges(a);
		world.SubscribeChanges(b);
		const EntityHandle id{ world.CreateEntity("mover") };
		auto* transform{ new TransformComponent() };
		world.GetEntity(id)->AddComponent(transform); // AddComponent = Structure + Fields/Transform の印

		std::vector<EntityChangeRecord> takenA{};
		world.TakeChanges(a, takenA);
		EXPECT_EQ(takenA.size(), 1u);
		EXPECT_EQ(world.PendingChangeCount(a), 0u) << "引き取った sink の表は空";
		EXPECT_EQ(world.PendingChangeCount(b), 1u) << "引き取っていない sink の表は残る";

		std::vector<EntityChangeRecord> takenB{};
		world.TakeChanges(b, takenB);
		ASSERT_EQ(takenB.size(), 1u);
		EXPECT_TRUE(takenB[0].entity == id);

		world.UnsubscribeChanges(b);
		transform->SetLocalTransform(Vector3f{ 1.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		EXPECT_EQ(world.PendingChangeCount(a), 1u);
		EXPECT_EQ(world.PendingChangeCount(b), 0u) << "解除した sink には届かない";
		world.UnsubscribeChanges(a);
	}

	/** sink が引き取った後、同じ tick(AdvanceChangeTick 無し)で同じ component が再び変わる → その sink に再び入る。 */
	TEST(WorldChangeSinkTest, ReinsertsAfterConsumeWithinSameTick)
	{
		World world{};
		TestSink a{};
		world.SubscribeChanges(a);
		const EntityHandle id{ world.CreateEntity("mover") };
		auto* transform{ new TransformComponent() };
		world.GetEntity(id)->AddComponent(transform);
		std::vector<EntityChangeRecord> taken{};
		world.TakeChanges(a, taken);

		transform->SetLocalTransform(Vector3f{ 1.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		world.TakeChanges(a, taken);
		ASSERT_EQ(taken.size(), 1u) << "1 回目の消費後の変更";
		EXPECT_TRUE(taken[0].entity == id);
		EXPECT_EQ(taken[0].kind, ChangeKind::Transform);

		// 従来リストの tick dedup とは独立: tick を進めずに再び書いても sink には入る(従来リストには入らない)。
		std::vector<EntityHandle> legacy{};
		world.TakeChangedEntities(legacy); // 従来リストを空にする(tick はそのまま)
		transform->SetLocalTransform(Vector3f{ 2.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		EXPECT_TRUE(world.ChangedEntities().empty()) << "従来リストは同じ tick では dedup(既存の挙動)";
		EXPECT_EQ(world.PendingChangeCount(a), 1u) << "sink の表は消費済みなら再び入る";
		world.UnsubscribeChanges(a);
	}

	/** 同じ entity の Transform と Fields が混ざると kind は OR、subtree は Transform 由来のまま残る。Fields だけなら subtree 無し。 */
	TEST(WorldChangeSinkTest, MixedKindsKeepSubtreeAndOrKinds)
	{
		World world{};
		TestSink a{};
		world.SubscribeChanges(a);
		const EntityHandle id{ world.CreateEntity("lamp") };
		auto* transform{ new TransformComponent() };
		auto* light{ new PointLightComponent() };
		world.GetEntity(id)->AddComponent(transform);
		world.GetEntity(id)->AddComponent(light);
		std::vector<EntityChangeRecord> taken{};
		world.TakeChanges(a, taken);

		light->SetIntensity(5.0f); // Fields(葉のコンポーネント)
		world.TakeChanges(a, taken);
		ASSERT_EQ(taken.size(), 1u);
		EXPECT_EQ(taken[0].kind, ChangeKind::Fields);
		EXPECT_FALSE(taken[0].subtree) << "葉の値の変更は子孫へ波及しない";

		light->SetIntensity(6.0f);
		transform->SetLocalTransform(Vector3f{ 1.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		light->SetIntensity(7.0f); // Transform の後に Fields が来ても subtree は消えない
		world.TakeChanges(a, taken);
		ASSERT_EQ(taken.size(), 1u) << "同じ entity は 1 件に併合";
		EXPECT_EQ(taken[0].kind, ChangeKind::Transform | ChangeKind::Fields);
		EXPECT_TRUE(taken[0].subtree) << "混合しても Transform 由来の subtree は残る";
		world.UnsubscribeChanges(a);
	}

	/** 親替えは Transform(+ subtree)。コンポーネントの削除は Structure(+ subtree)。 */
	TEST(WorldChangeSinkTest, ReparentIsTransformAndDestroyComponentIsStructure)
	{
		World world{};
		TestSink a{};
		world.SubscribeChanges(a);
		const EntityHandle parent{ world.CreateEntity("parent") };
		const EntityHandle child{ world.CreateEntity("child") };
		auto* childLight{ new PointLightComponent() };
		world.GetEntity(child)->AddComponent(childLight);
		std::vector<EntityChangeRecord> taken{};
		world.TakeChanges(a, taken);

		ASSERT_TRUE(world.SetParent(child, parent));
		world.TakeChanges(a, taken);
		const EntityChangeRecord* reparented{ FindRecord(taken, child) };
		ASSERT_NE(reparented, nullptr);
		EXPECT_EQ(reparented->kind, ChangeKind::Transform) << "親替えは姿勢の変更(構造の再導出は要らない)";
		EXPECT_TRUE(reparented->subtree);

		world.GetEntity(child)->DestroyComponentImmediate(childLight->GetComponentHandle());
		world.TakeChanges(a, taken);
		const EntityChangeRecord* destroyed{ FindRecord(taken, child) };
		ASSERT_NE(destroyed, nullptr);
		EXPECT_TRUE(HasAnyChange(destroyed->kind, ChangeKind::Structure));
		world.UnsubscribeChanges(a);
	}

	/** 購読が無いときは何も積まれず費用も無い。従来リストは従来どおり積まれる。 */
	TEST(WorldChangeSinkTest, NoSubscriptionLeavesLegacyListIntact)
	{
		World world{};
		const EntityHandle id{ world.CreateEntity("mover") };
		auto* transform{ new TransformComponent() };
		world.GetEntity(id)->AddComponent(transform);
		transform->SetLocalTransform(Vector3f{ 1.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		EXPECT_EQ(CountInList(world.ChangedEntities(), id), 1u);
		TestSink unsubscribed{};
		EXPECT_EQ(world.PendingChangeCount(unsubscribed), 0u);
	}

	/** IsReady: NotifyEntityReady の前は偽、後は真。観測者のコールバック内でも真。無効 id は偽。 */
	TEST(WorldChangeSinkTest, IsReadyFollowsNotifyEntityReady)
	{
		struct ReadyProbe final : WorldObserver
		{
			World* world{ nullptr };
			bool readyInsideCallback{ false };
			void OnEntityReady(EntityHandle id, Entity&) override { readyInsideCallback = world->IsReady(id); }
		};
		World world{};
		ReadyProbe probe{};
		probe.world = &world;
		world.AddObserver(probe);
		const EntityHandle id{ world.CreateEntity("box") };
		world.GetEntity(id)->AddComponent(new TransformComponent());
		EXPECT_FALSE(world.IsReady(id)) << "完成通知の前";
		EXPECT_FALSE(world.GetEntity(id)->IsReady());
		world.NotifyEntityReady(id);
		EXPECT_TRUE(world.IsReady(id));
		EXPECT_TRUE(probe.readyInsideCallback) << "観測者へ配る前に立てる";
		EXPECT_FALSE(world.IsReady(EntityHandle{})) << "無効 id";
		world.RemoveObserver(probe);
	}
}
