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

#include <vector>

// 変更検出(Docs/Design/ComponentBinding.md R2 / R3 / §3 / §5)の検証:
//  - セッターの MarkChanged が、World を購読している全 sink の未消費表へ「無ければ挿入・あれば OR」で積む。
//  - 消費者(binder の flush 相当)は TakeChanges で表を丸ごと引き取り、直後に AdvanceChangeTick する。
//  - dedup は sink の表の単位(消費した sink へは同じ tick でも再び入る)。
//  - 変更の種類(ChangeKind)は OR、伝播範囲(subtree)は Kind と独立の軸。
namespace
{
	using namespace zen;

	struct TestSink final : ChangeSink {};

	/** 購読 + 引き取りの作業台。World より後に宣言する(先に解除)。 */
	struct Consumer final
	{
		explicit Consumer(World& world) : _world{ world } { _world.SubscribeChanges(sink); }
		~Consumer() { _world.UnsubscribeChanges(sink); }

		/** flush 相当: 表を引き取って tick を前進させる。 */
		std::vector<EntityChangeRecord> Flush()
		{
			std::vector<EntityChangeRecord> taken{};
			_world.TakeChanges(sink, taken);
			_world.AdvanceChangeTick();
			return taken;
		}

		[[nodiscard]] size_t Pending() const noexcept { return _world.PendingChangeCount(sink); }

		TestSink sink{};

	private:
		World& _world;
	};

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

	[[nodiscard]] size_t CountRecords(const std::vector<EntityChangeRecord>& records, const EntityHandle id)
	{
		size_t count{ 0 };
		for (const EntityChangeRecord& record : records)
		{
			count += record.entity == id ? 1u : 0u;
		}
		return count;
	}

	TEST(ChangeDetectionTest, SetterMarksOwnerEntityOnce)
	{
		World world{};
		Consumer consumer{ world };
		const EntityHandle id{ world.CreateEntity("mover") };
		auto* transform{ new TransformComponent() };
		world.GetEntity(id)->AddComponent(transform);

		// AddComponent 自体が 1 件積む。引き取ってクリーンな状態から始める。
		const std::vector<EntityChangeRecord> drained{ consumer.Flush() };
		EXPECT_EQ(CountRecords(drained, id), 1u);
		EXPECT_EQ(consumer.Pending(), 0u);

		// 同一フレーム内の再マークは併合: 何度書いても Entity は 1 件(Kind は OR)。
		transform->SetLocalTransform(Vector3f{ 1.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		transform->SetLocalTransform(Vector3f{ 2.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		transform->SetLocalTransform(Vector3f{ 3.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		EXPECT_EQ(consumer.Pending(), 1u);
		EXPECT_EQ(transform->GetChangedTick(), world.CurrentChangeTick()) << "最終マーク時刻は今フレーム";
		const std::vector<EntityChangeRecord> taken{ consumer.Flush() };
		ASSERT_EQ(taken.size(), 1u);
		EXPECT_EQ(taken[0].kind, ChangeKind::Transform);
		EXPECT_TRUE(taken[0].subtree);
	}

	TEST(ChangeDetectionTest, TakeClearsTableAndLaterMarksAreTakenAgain)
	{
		World world{};
		Consumer consumer{ world };
		const EntityHandle id{ world.CreateEntity("mover") };
		auto* transform{ new TransformComponent() };
		world.GetEntity(id)->AddComponent(transform);

		// flush 相当: 引き取り(表は空になる)→ tick 前進。
		const std::vector<EntityChangeRecord> frame1{ consumer.Flush() };
		EXPECT_EQ(CountRecords(frame1, id), 1u);
		EXPECT_EQ(consumer.Pending(), 0u);

		// 前進後のマーク(=次フレームの変更)は再び積まれる(取り零しなし)。
		transform->SetLocalTransform(Vector3f{ 5.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		const std::vector<EntityChangeRecord> frame2{ consumer.Flush() };
		EXPECT_EQ(CountRecords(frame2, id), 1u);

		// 変更が無いフレームは空のまま。
		const std::vector<EntityChangeRecord> frame3{ consumer.Flush() };
		EXPECT_TRUE(frame3.empty());
	}

	TEST(ChangeDetectionTest, DistinctComponentsOfSameEntityMergeIntoOneRecord)
	{
		World world{};
		Consumer consumer{ world };
		const EntityHandle id{ world.CreateEntity("lit") };
		Entity* entity{ world.GetEntity(id) };
		auto* light{ new PointLightComponent() }; // RequireComponent=Transform が先に自動追加される
		entity->AddComponent(light);
		TransformComponent* transform{ entity->FindComponentByType<TransformComponent>() };
		ASSERT_NE(transform, nullptr);
		(void)consumer.Flush();

		// 別コンポーネントのマークでも所有 Entity は同じ = 1 件に併合され、Kind は両方の OR。
		transform->SetLocalTransform(Vector3f{ 1.0f, 2.0f, 3.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		light->SetIntensity(123.0f);
		const std::vector<EntityChangeRecord> taken{ consumer.Flush() };
		ASSERT_EQ(CountRecords(taken, id), 1u);
		EXPECT_EQ(taken[0].kind, ChangeKind::Transform | ChangeKind::Fields);
	}

	TEST(ChangeDetectionTest, SetParentMarksChildForSubtreeResync)
	{
		World world{};
		Consumer consumer{ world };
		const EntityHandle parent{ world.CreateEntity("parent") };
		const EntityHandle child{ world.CreateEntity("child") };
		(void)consumer.Flush();

		// 親替えは world transform(階層合成)を変える = 子が Transform + subtree で積まれる
		// (子孫への伝播は消費側 SyncEntity のサブツリー再帰が担保する)。
		ASSERT_TRUE(world.SetParent(child, parent));
		const std::vector<EntityChangeRecord> taken{ consumer.Flush() };
		const EntityChangeRecord* record{ FindRecord(taken, child) };
		ASSERT_NE(record, nullptr);
		EXPECT_EQ(record->kind, ChangeKind::Transform);
		EXPECT_TRUE(record->subtree);

		// 循環(親を自分の子孫へ)は拒否され、積まれない。
		EXPECT_FALSE(world.SetParent(parent, child));
		EXPECT_EQ(consumer.Pending(), 0u);
	}

	TEST(ChangeDetectionTest, DestroyComponentMarksEntityAsStructure)
	{
		World world{};
		Consumer consumer{ world };
		const EntityHandle id{ world.CreateEntity("holder") };
		auto* transform{ new TransformComponent() };
		world.GetEntity(id)->AddComponent(transform);
		(void)consumer.Flush();

		// 破棄も「変更」(消費側の SyncEntity diff が binding 索引の残滓を掃除する)。
		world.GetEntity(id)->DestroyComponent(transform->GetComponentHandle());
		world.FlushPendingDestroys(); // 同期点(破棄は遅延。テストは World の所有者として明示する)
		const std::vector<EntityChangeRecord> taken{ consumer.Flush() };
		const EntityChangeRecord* record{ FindRecord(taken, id) };
		ASSERT_NE(record, nullptr);
		EXPECT_TRUE(HasAnyChange(record->kind, ChangeKind::Structure));
		EXPECT_TRUE(record->subtree) << "Transform の削除は子孫のワールド姿勢も変える";
	}

	// 伝播範囲(subtree)は Kind と独立の軸: 子孫のワールド姿勢を変える変更(TransformComponent・親替え)だけが立つ。
	// component に閉じた値(ライトの強度)は立たない = 消費側は当該 entity で止める。
	TEST(ChangeDetectionTest, LeafComponentChangeDoesNotRequestSubtreeResync)
	{
		World world{};
		Consumer consumer{ world };
		const EntityHandle id{ world.CreateEntity("lit") };
		auto* transform{ new TransformComponent() };
		auto* light{ new PointLightComponent() };
		world.GetEntity(id)->AddComponent(transform);
		world.GetEntity(id)->AddComponent(light);
		(void)consumer.Flush();

		// ライトの強度は子孫に影響しない = subtree 無し。
		light->SetIntensity(42.0f);
		std::vector<EntityChangeRecord> taken{ consumer.Flush() };
		ASSERT_EQ(CountRecords(taken, id), 1u);
		EXPECT_EQ(taken[0].kind, ChangeKind::Fields);
		EXPECT_FALSE(taken[0].subtree);

		// local transform は子孫の world transform を変える = subtree あり。
		transform->SetLocalTransform(Vector3f{ 1.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		taken = consumer.Flush();
		ASSERT_EQ(CountRecords(taken, id), 1u);
		EXPECT_EQ(taken[0].kind, ChangeKind::Transform);
		EXPECT_TRUE(taken[0].subtree);
	}

	// component を特定できない構造変更(AddChangedEntity の既定)は安全側(Structure + Subtree)へ倒す。
	TEST(ChangeDetectionTest, ExplicitStructuralChangeDefaultsToStructureAndSubtree)
	{
		World world{};
		Consumer consumer{ world };
		const EntityHandle id{ world.CreateEntity("e") };
		(void)consumer.Flush();

		world.AddChangedEntity(id);
		std::vector<EntityChangeRecord> taken{ consumer.Flush() };
		ASSERT_EQ(CountRecords(taken, id), 1u);
		EXPECT_EQ(taken[0].kind, ChangeKind::Structure);
		EXPECT_TRUE(taken[0].subtree);

		// 範囲と種類は呼び手が狭められる。
		world.AddChangedEntity(id, ChangePropagation::Entity, ChangeKind::Fields);
		taken = consumer.Flush();
		ASSERT_EQ(CountRecords(taken, id), 1u);
		EXPECT_EQ(taken[0].kind, ChangeKind::Fields);
		EXPECT_FALSE(taken[0].subtree);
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

		// tick を進めずに再び書いても入る(dedup は component の tick ではなく sink の表の単位)。
		transform->SetLocalTransform(Vector3f{ 2.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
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

	/** 購読が無いときは何も積まれず(費用も無く)、マークは最終時刻を写すだけ。 */
	TEST(WorldChangeSinkTest, NoSubscriptionIsNoopButKeepsChangedTick)
	{
		World world{};
		const EntityHandle id{ world.CreateEntity("mover") };
		auto* transform{ new TransformComponent() };
		world.GetEntity(id)->AddComponent(transform);
		transform->SetLocalTransform(Vector3f{ 1.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		EXPECT_EQ(transform->GetChangedTick(), world.CurrentChangeTick());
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

	/**
	* 記録は部品ごと(R3): MarkChanged した部品だけが列挙され、他の部品の KindFor は None(触らなくてよい)。
	* Transform は Entity のワールド姿勢の変更 = 全部品の KindFor に Transform ビットが加わるが、ComponentChanged は Transform 部品だけ。
	* 同じ部品の二度目の変更は 1 件に OR。
	*/
	TEST(WorldChangeSinkTest, RecordsListChangedComponents)
	{
		World world{};
		Consumer consumer{ world };
		const EntityHandle id{ world.CreateEntity("lamp") };
		auto* transform{ new TransformComponent() };
		auto* light{ new PointLightComponent() };
		world.GetEntity(id)->AddComponent(transform);
		world.GetEntity(id)->AddComponent(light);
		const uint64_t transformSerial{ transform->GetComponentHandle().serial };
		const uint64_t lightSerial{ light->GetComponentHandle().serial };
		{
			const std::vector<EntityChangeRecord> added{ consumer.Flush() };
			ASSERT_EQ(added.size(), 1u);
			EXPECT_FALSE(added[0].entityWide);
			EXPECT_EQ(added[0].Components().size(), 2u) << "追加の印は部品ごと(Transform と PointLight)";
		}

		light->SetIntensity(2.0f);
		{
			const std::vector<EntityChangeRecord> taken{ consumer.Flush() };
			ASSERT_EQ(taken.size(), 1u);
			const EntityChangeRecord& record{ taken[0] };
			EXPECT_FALSE(record.entityWide);
			ASSERT_EQ(record.Components().size(), 1u);
			EXPECT_EQ(record.Components()[0].component, lightSerial);
			EXPECT_EQ(record.KindFor(lightSerial), ChangeKind::Fields);
			EXPECT_EQ(record.KindFor(transformSerial), ChangeKind::None) << "触られていない部品";
			EXPECT_TRUE(record.ComponentChanged(lightSerial));
			EXPECT_FALSE(record.ComponentChanged(transformSerial));
		}

		transform->SetLocalTransform(Vector3f{ 1.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		light->SetIntensity(3.0f);
		light->SetIntensity(4.0f);
		{
			const std::vector<EntityChangeRecord> taken{ consumer.Flush() };
			ASSERT_EQ(taken.size(), 1u);
			const EntityChangeRecord& record{ taken[0] };
			EXPECT_EQ(record.kind, ChangeKind::Transform | ChangeKind::Fields);
			EXPECT_TRUE(record.subtree);
			ASSERT_EQ(record.Components().size(), 2u) << "同じ部品の二度目は 1 件に OR";
			EXPECT_EQ(record.KindFor(transformSerial), ChangeKind::Transform);
			EXPECT_EQ(record.KindFor(lightSerial), ChangeKind::Transform | ChangeKind::Fields) << "Transform ビットは全部品に波及";
			EXPECT_TRUE(record.ComponentChanged(transformSerial));
			EXPECT_TRUE(record.ComponentChanged(lightSerial));
			EXPECT_EQ(record.KindFor(0xFFFFu), ChangeKind::Transform) << "列挙に無い部品にも Transform だけは効く";
			EXPECT_FALSE(record.ComponentChanged(0xFFFFu));
		}
	}

	/** 部品を特定できない変更(World::AddChangedEntity)と、変わった部品が上限を超えた記録は entityWide(全部品が kind)。 */
	TEST(WorldChangeSinkTest, EntityWideWhenComponentUnknownOrTooMany)
	{
		World world{};
		Consumer consumer{ world };
		const EntityHandle id{ world.CreateEntity("many") };
		auto* transform{ new TransformComponent() };
		world.GetEntity(id)->AddComponent(transform);
		const uint64_t transformSerial{ transform->GetComponentHandle().serial };
		std::vector<PointLightComponent*> lights{};
		for (uint32_t i{ 0 }; i < EntityChangeRecord::kMaxComponents; ++i)
		{
			lights.push_back(new PointLightComponent());
			world.GetEntity(id)->AddComponent(lights.back());
		}
		{
			const std::vector<EntityChangeRecord> added{ consumer.Flush() };
			ASSERT_EQ(added.size(), 1u);
			EXPECT_TRUE(added[0].entityWide) << "Transform + kMaxComponents 個 = 上限超過";
			EXPECT_TRUE(added[0].Components().empty());
			EXPECT_EQ(added[0].KindFor(transformSerial), added[0].kind);
		}

		for (PointLightComponent* light : lights)
		{
			light->SetIntensity(2.0f);
		}
		{
			const std::vector<EntityChangeRecord> taken{ consumer.Flush() };
			ASSERT_EQ(taken.size(), 1u);
			EXPECT_FALSE(taken[0].entityWide) << "ちょうど上限までは列挙";
			EXPECT_EQ(taken[0].Components().size(), static_cast<size_t>(EntityChangeRecord::kMaxComponents));
			EXPECT_EQ(taken[0].KindFor(transformSerial), ChangeKind::None);
		}

		world.AddChangedEntity(id);
		{
			const std::vector<EntityChangeRecord> taken{ consumer.Flush() };
			ASSERT_EQ(taken.size(), 1u);
			EXPECT_TRUE(taken[0].entityWide) << "部品を特定できない変更";
			EXPECT_EQ(taken[0].kind, ChangeKind::Structure);
			EXPECT_EQ(taken[0].KindFor(transformSerial), ChangeKind::Structure);
			EXPECT_TRUE(taken[0].ComponentChanged(transformSerial));
		}
	}

	/** 記録の併合(結線要求の表など): 部品の列挙は OR、entityWide は伝染する。 */
	TEST(WorldChangeSinkTest, MergeCombinesComponentLists)
	{
		const EntityHandle id{ 7 };
		EntityChangeRecord a{};
		a.entity = id;
		a.Add(ChangeKind::Fields, false, 1);
		EntityChangeRecord b{};
		b.entity = id;
		b.Add(ChangeKind::Transform, true, 2);
		b.Add(ChangeKind::Structure, false, 1);
		a.Merge(b);
		EXPECT_EQ(a.kind, ChangeKind::Transform | ChangeKind::Fields | ChangeKind::Structure);
		EXPECT_TRUE(a.subtree);
		EXPECT_FALSE(a.entityWide);
		ASSERT_EQ(a.Components().size(), 2u);
		EXPECT_EQ(a.KindFor(1), ChangeKind::Transform | ChangeKind::Fields | ChangeKind::Structure);
		EXPECT_EQ(a.KindFor(2), ChangeKind::Transform);
		EXPECT_EQ(a.KindFor(3), ChangeKind::Transform) << "列挙に無い部品は Transform の波及だけ";
		EXPECT_FALSE(a.ComponentChanged(3));

		a.Merge(EntityChangeRecord::EntityWide(id, ChangeKind::Fields, false));
		EXPECT_TRUE(a.entityWide);
		EXPECT_TRUE(a.Components().empty());
		EXPECT_EQ(a.KindFor(3), ChangeKind::Transform | ChangeKind::Fields | ChangeKind::Structure);
		EXPECT_TRUE(a.ComponentChanged(3));
	}
}
