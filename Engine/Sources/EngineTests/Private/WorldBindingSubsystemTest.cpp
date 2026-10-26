#include <ZnEngine/Entity/WorldBindingSubsystem.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Components/PointLightComponent.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Reflection/Cast.h>
#include <gtest/gtest.h>

#include <unordered_map>
#include <unordered_set>
#include <vector>

// 結線層の共通契約(Docs/Design/ComponentBinding.md §4.2 D4 / D5 / §4.3)を、型固有の部分を差し替えた偽の層で検証する。
// 「関係するコンポーネント」= PointLightComponent(Engine にある純データの型を印に使うだけ。描画とは無関係)。
namespace
{
	using namespace zen;

	class FakeBindingLayer final : public WorldBindingSubsystem
	{
	public:
		explicit FakeBindingLayer(World& world) : WorldBindingSubsystem{ world } {}

		struct BoundState final
		{
			float intensity{ 0.0f }; // Bind 時に読んだ値(初期値で結線していないことの検証)
			uint32_t lightCount{ 0 };
		};

		std::unordered_map<uint64_t, BoundState> states{};
		std::unordered_set<uint64_t> pendingEntities{};        // Bind が Pending を返す Entity(テストが決める)
		std::vector<EntityHandle> readyPending{};              // 次の CollectReadyPending で答える Entity
		std::vector<ChangeKind> changedKinds{};                // OnBoundEntityChanged に届いた kind(順)
		std::vector<bool> relevantChangedFlags{};              // 同上: 自分の部品(PointLight)が変更に含まれていたか(順)
		ChangeAction changeAction{ ChangeAction::Rebind };
		uint32_t unbindCalls{ 0 };
		uint32_t processedCalls{ 0 };

	protected:
		bool IsRelevant(const EntityComponent& component) const override
		{
			return Cast<const PointLightComponent>(&component) != nullptr;
		}

		BindResult Bind(const EntityHandle id, Entity& entity) override
		{
			const uint64_t raw{ static_cast<uint64_t>(id) };
			states.erase(raw); // 冪等: 既にあれば作り直し
			if (pendingEntities.contains(raw))
			{
				return BindResult::Pending;
			}
			BoundState state{};
			entity.ForEachComponent([&state](const EntityComponent& component)
			{
				if (const PointLightComponent* light{ Cast<const PointLightComponent>(&component) })
				{
					state.intensity = light->GetIntensity();
					++state.lightCount;
				}
			});
			if (state.lightCount == 0)
			{
				return BindResult::NotNeeded;
			}
			states.emplace(raw, state);
			return BindResult::Bound;
		}

		void Unbind(const EntityHandle id) override
		{
			++unbindCalls;
			states.erase(static_cast<uint64_t>(id));
			pendingEntities.erase(static_cast<uint64_t>(id));
		}

		ChangeAction OnBoundEntityChanged(EntityHandle /*id*/, Entity& entity, const EntityChangeRecord& change) override
		{
			changedKinds.push_back(change.kind);
			relevantChangedFlags.push_back(AnyRelevantChanged(entity, change));
			return changeAction;
		}

		void CollectReadyPending(std::vector<EntityHandle>& out) override
		{
			out.insert(out.end(), readyPending.begin(), readyPending.end());
			readyPending.clear();
		}

		void OnBindRequestsProcessed() override { ++processedCalls; }
	};

	struct Fixture final
	{
		World world{};
		FakeBindingLayer layer{ world }; // World より後に宣言 = 先に破棄(購読の RAII)

		[[nodiscard]] EntityHandle CreateReadyLightEntity(const char* name, const float intensity)
		{
			const EntityHandle id{ world.CreateEntity(name) };
			auto* light{ new PointLightComponent() };
			world.GetEntity(id)->AddComponent(light); // RequireComponent = Transform が先に付く
			light->SetIntensity(intensity);
			world.NotifyEntityReady(id);
			return id;
		}
	};

	/** Ready は即結線せず、同期点で 1 回だけ結線する(AddComponent の変更マークと Ready が 1 要求に併合される)。 */
	TEST(WorldBindingSubsystemTest, ReadyIsDeferredToSyncPointAndBindsOnce)
	{
		Fixture f{};
		const EntityHandle id{ f.CreateReadyLightEntity("lamp", 3.0f) };
		EXPECT_EQ(f.layer.BindCallCount(), 0u) << "Ready の時点では結線しない(D4)";
		EXPECT_FALSE(f.layer.IsBound(id));
		EXPECT_EQ(f.layer.PendingBindRequestCount(), 1u);

		f.layer.ProcessBindRequests();
		EXPECT_EQ(f.layer.BindCallCount(), 1u) << "Ready + Added の変更 = 1 回の Bind";
		EXPECT_TRUE(f.layer.IsBound(id));
		EXPECT_EQ(f.layer.BoundEntityCount(), 1u);
		EXPECT_EQ(f.layer.processedCalls, 1u);
		ASSERT_TRUE(f.layer.states.contains(static_cast<uint64_t>(id)));
		EXPECT_FLOAT_EQ(f.layer.states[static_cast<uint64_t>(id)].intensity, 3.0f);

		f.layer.ProcessBindRequests();
		EXPECT_EQ(f.layer.BindCallCount(), 1u) << "変更が無ければ何もしない";
		EXPECT_TRUE(f.layer.changedKinds.empty());
	}

	/** Ready 済み Entity への Added は同期点で結線され、結線時の値はプロパティ適用後の値(初期値で即時結線しない)。 */
	TEST(WorldBindingSubsystemTest, LateAddBindsAtSyncPointWithAppliedValues)
	{
		Fixture f{};
		const EntityHandle id{ f.world.CreateEntity("later") };
		f.world.GetEntity(id)->AddComponent(new TransformComponent());
		f.world.NotifyEntityReady(id);
		f.layer.ProcessBindRequests();
		EXPECT_EQ(f.layer.BindCallCount(), 1u);
		EXPECT_FALSE(f.layer.IsBound(id)) << "関係する部品が無い = NotNeeded";

		auto* light{ new PointLightComponent() };
		f.world.GetEntity(id)->AddComponent(light);
		light->SetIntensity(7.0f); // Added の後にプロパティが来る(cooked / エディタの順)
		EXPECT_FALSE(f.layer.IsBound(id)) << "Added の時点では結線しない";
		f.layer.ProcessBindRequests();
		EXPECT_EQ(f.layer.BindCallCount(), 2u);
		ASSERT_TRUE(f.layer.IsBound(id));
		EXPECT_FLOAT_EQ(f.layer.states[static_cast<uint64_t>(id)].intensity, 7.0f) << "適用後の値で結線";
	}

	/** Ready 前の Added / Changed は捨てる(Ready で丸ごと 1 回)。 */
	TEST(WorldBindingSubsystemTest, AddedBeforeReadyIsIgnoredUntilReady)
	{
		Fixture f{};
		const EntityHandle id{ f.world.CreateEntity("building") };
		auto* light{ new PointLightComponent() };
		f.world.GetEntity(id)->AddComponent(light);
		light->SetIntensity(2.0f);
		f.layer.ProcessBindRequests();
		EXPECT_EQ(f.layer.BindCallCount(), 0u) << "Ready 前は結線しない";
		EXPECT_EQ(f.layer.PendingBindRequestCount(), 0u) << "Ready 前の要求は積まれない(残らない)";

		f.world.NotifyEntityReady(id);
		f.layer.ProcessBindRequests();
		EXPECT_EQ(f.layer.BindCallCount(), 1u);
		EXPECT_TRUE(f.layer.IsBound(id));
	}

	/** 結線済み Entity の変更は OnBoundEntityChanged へ(kind 付き)。Rebind なら Bind、Live なら呼ばない。 */
	TEST(WorldBindingSubsystemTest, ChangesOnBoundEntityAreClassifiedByLayer)
	{
		Fixture f{};
		const EntityHandle id{ f.CreateReadyLightEntity("lamp", 1.0f) };
		f.layer.ProcessBindRequests();
		PointLightComponent* light{ f.world.GetEntity(id)->FindComponentByType<PointLightComponent>() };
		TransformComponent* transform{ f.world.GetEntity(id)->FindComponentByType<TransformComponent>() };

		light->SetIntensity(5.0f); // Fields
		f.layer.ProcessBindRequests();
		ASSERT_EQ(f.layer.changedKinds.size(), 1u);
		EXPECT_EQ(f.layer.changedKinds[0], ChangeKind::Fields);
		EXPECT_EQ(f.layer.BindCallCount(), 2u) << "既定 = Rebind";
		EXPECT_FLOAT_EQ(f.layer.states[static_cast<uint64_t>(id)].intensity, 5.0f);

		f.layer.changeAction = FakeBindingLayer::ChangeAction::Live;
		transform->SetLocalTransform(Vector3f{ 1.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		light->SetIntensity(6.0f);
		f.layer.ProcessBindRequests();
		ASSERT_EQ(f.layer.changedKinds.size(), 2u);
		EXPECT_EQ(f.layer.changedKinds[1], ChangeKind::Transform | ChangeKind::Fields) << "同期点の変更は OR で 1 回";
		EXPECT_EQ(f.layer.BindCallCount(), 2u) << "Live は作り直さない";

		f.layer.changeAction = FakeBindingLayer::ChangeAction::None;
		light->SetIntensity(7.0f);
		f.layer.ProcessBindRequests();
		EXPECT_EQ(f.layer.BindCallCount(), 2u);
	}

	/** 同じ同期点の Added(Bind 要求)は Changed を吸収する(Bind の後に残った Changed で再 Rebind しない)。 */
	TEST(WorldBindingSubsystemTest, BindRequestAbsorbsChangesInSameSyncPoint)
	{
		Fixture f{};
		const EntityHandle id{ f.CreateReadyLightEntity("lamp", 1.0f) };
		f.layer.ProcessBindRequests();
		ASSERT_EQ(f.layer.BindCallCount(), 1u);

		PointLightComponent* first{ f.world.GetEntity(id)->FindComponentByType<PointLightComponent>() };
		first->SetIntensity(9.0f);                                  // Changed
		f.world.GetEntity(id)->AddComponent(new PointLightComponent()); // Added(= Bind 要求)
		f.layer.ProcessBindRequests();
		EXPECT_EQ(f.layer.BindCallCount(), 2u) << "1 回だけ作り直す";
		EXPECT_TRUE(f.layer.changedKinds.empty()) << "Bind が Changed を吸収した";
		EXPECT_EQ(f.layer.states[static_cast<uint64_t>(id)].lightCount, 2u);
	}

	/** Removing は即時に外し、残った部品で同期点に結線し直す。最後の部品が外れたら NotNeeded(結線なし)。 */
	TEST(WorldBindingSubsystemTest, RemovingUnbindsImmediatelyAndRebindsFromRemainingParts)
	{
		Fixture f{};
		const EntityHandle id{ f.CreateReadyLightEntity("lamp", 1.0f) };
		auto* second{ new PointLightComponent() };
		f.world.GetEntity(id)->AddComponent(second);
		f.layer.ProcessBindRequests();
		ASSERT_TRUE(f.layer.IsBound(id));
		ASSERT_EQ(f.layer.states[static_cast<uint64_t>(id)].lightCount, 2u);

		f.world.GetEntity(id)->DestroyComponentImmediate(second->GetComponentHandle());
		EXPECT_EQ(f.layer.unbindCalls, 1u) << "解除は即時(寿命に縛られる)";
		EXPECT_FALSE(f.layer.IsBound(id));
		const uint64_t bindsBefore{ f.layer.BindCallCount() };
		f.layer.ProcessBindRequests();
		EXPECT_EQ(f.layer.BindCallCount(), bindsBefore + 1u) << "残った部品で結線し直す";
		ASSERT_TRUE(f.layer.IsBound(id));
		EXPECT_EQ(f.layer.states[static_cast<uint64_t>(id)].lightCount, 1u);

		PointLightComponent* last{ f.world.GetEntity(id)->FindComponentByType<PointLightComponent>() };
		f.world.GetEntity(id)->DestroyComponent(last->GetComponentHandle()); // 遅延破棄
		f.layer.ProcessBindRequests();
		EXPECT_TRUE(f.layer.IsBound(id)) << "遅延破棄 = flush までは生きている(同期点では結線が残る。D5)";
		f.world.FlushPendingDestroys();
		EXPECT_FALSE(f.layer.IsBound(id)) << "Removing で即時解除";
		f.layer.ProcessBindRequests();
		EXPECT_FALSE(f.layer.IsBound(id)) << "部品が無い = NotNeeded";
	}

	/** 資産待ち(Pending)の解除は Bind 要求へ併合され、同じ同期点の Added と合わせて Bind は 1 回。 */
	TEST(WorldBindingSubsystemTest, ReadyPendingMergesIntoSingleBindPath)
	{
		Fixture f{};
		const EntityHandle id{ f.world.CreateEntity("waiting") };
		f.layer.pendingEntities.insert(static_cast<uint64_t>(id));
		auto* light{ new PointLightComponent() };
		f.world.GetEntity(id)->AddComponent(light);
		f.world.NotifyEntityReady(id);
		f.layer.ProcessBindRequests();
		EXPECT_EQ(f.layer.BindCallCount(), 1u);
		EXPECT_FALSE(f.layer.IsBound(id)) << "Pending = 結線なし";

		// 待ちが解けた同じ同期点で部品も足す → 結線は 1 回(再試行と Bind 要求の併合)。
		f.layer.pendingEntities.erase(static_cast<uint64_t>(id));
		f.layer.readyPending.push_back(id);
		f.world.GetEntity(id)->AddComponent(new PointLightComponent());
		f.layer.ProcessBindRequests();
		EXPECT_EQ(f.layer.BindCallCount(), 2u) << "待ちの解除 + Added で 1 回";
		EXPECT_TRUE(f.layer.IsBound(id));
		EXPECT_EQ(f.layer.states[static_cast<uint64_t>(id)].lightCount, 2u);
	}

	/** Entity の破棄は結線を即時に外し、積まれていた要求は失効する。 */
	TEST(WorldBindingSubsystemTest, DestroyedEntityUnbindsAndExpiresRequests)
	{
		Fixture f{};
		const EntityHandle id{ f.CreateReadyLightEntity("lamp", 1.0f) };
		f.layer.ProcessBindRequests();
		f.world.GetEntity(id)->FindComponentByType<PointLightComponent>()->SetIntensity(4.0f); // 要求が積まれる
		f.world.DestroyEntity(id);
		f.world.FlushPendingDestroys();
		EXPECT_EQ(f.layer.unbindCalls, 1u);
		EXPECT_FALSE(f.layer.IsBound(id));
		const uint64_t bindsBefore{ f.layer.BindCallCount() };
		f.layer.ProcessBindRequests();
		EXPECT_EQ(f.layer.BindCallCount(), bindsBefore) << "死んだ Entity の要求は失効";
		EXPECT_TRUE(f.layer.changedKinds.empty());
		EXPECT_EQ(f.layer.BoundEntityCount(), 0u);
	}

	/** 関係する部品を持たない Entity の変更(Transform だけの Entity が動く)は Bind を呼ばない(全 Entity を走査しない)。 */
	TEST(WorldBindingSubsystemTest, ChangesOnIrrelevantEntitiesDoNotBind)
	{
		Fixture f{};
		const EntityHandle id{ f.world.CreateEntity("mover") };
		auto* transform{ new TransformComponent() };
		f.world.GetEntity(id)->AddComponent(transform);
		f.world.NotifyEntityReady(id);
		f.layer.ProcessBindRequests();
		EXPECT_EQ(f.layer.BindCallCount(), 1u) << "Ready は常に 1 回評価(NotNeeded)";
		for (int32_t i{ 0 }; i < 5; ++i)
		{
			transform->SetLocalTransform(Vector3f{ static_cast<float>(i), 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
			f.layer.ProcessBindRequests();
		}
		EXPECT_EQ(f.layer.BindCallCount(), 1u) << "関係する部品が無い Entity の変更は結線要求にならない";
		EXPECT_TRUE(f.layer.changedKinds.empty());

		// 明示の要求(RequestBind)は同期点で Bind を 1 回呼ぶ。
		f.layer.RequestBind(id);
		f.layer.RequestBind(id);
		f.layer.ProcessBindRequests();
		EXPECT_EQ(f.layer.BindCallCount(), 2u) << "併合されて 1 回";
	}

	/**
	* 記録は部品ごと(R3): 結線済み Entity の変更が届いたとき、層は AnyRelevantChanged で「自分の部品が触られたか」を引ける。
	* Transform だけ(他の層の部品)なら偽、自分の部品が混ざれば真、部品を特定できない変更(World::AddChangedEntity)は真(安全側)。
	* 同期点をまたいだ要求の併合も部品の列挙を保つ。
	*/
	TEST(WorldBindingSubsystemTest, LayerSeesWhichComponentsChanged)
	{
		Fixture f{};
		f.layer.changeAction = WorldBindingSubsystem::ChangeAction::Live;
		const EntityHandle id{ f.CreateReadyLightEntity("lamp", 1.0f) };
		f.layer.ProcessBindRequests();
		TransformComponent* transform{ f.world.GetEntity(id)->FindComponentByType<TransformComponent>() };
		PointLightComponent* light{ f.world.GetEntity(id)->FindComponentByType<PointLightComponent>() };
		ASSERT_NE(transform, nullptr);
		ASSERT_NE(light, nullptr);

		transform->SetLocalTransform(Vector3f{ 1.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		f.layer.ProcessBindRequests();
		ASSERT_EQ(f.layer.relevantChangedFlags.size(), 1u);
		EXPECT_FALSE(f.layer.relevantChangedFlags[0]) << "Transform だけ = 自分の部品(PointLight)は触られていない";
		EXPECT_EQ(f.layer.changedKinds[0], ChangeKind::Transform);

		light->SetIntensity(2.0f);
		transform->SetLocalTransform(Vector3f{ 2.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		f.layer.ProcessBindRequests();
		ASSERT_EQ(f.layer.relevantChangedFlags.size(), 2u);
		EXPECT_TRUE(f.layer.relevantChangedFlags[1]) << "自分の部品が混ざった";
		EXPECT_EQ(f.layer.changedKinds[1], ChangeKind::Transform | ChangeKind::Fields);

		f.world.AddChangedEntity(id, ChangePropagation::Entity, ChangeKind::Fields); // 部品を特定できない外部の無効化
		f.layer.ProcessBindRequests();
		ASSERT_EQ(f.layer.relevantChangedFlags.size(), 3u);
		EXPECT_TRUE(f.layer.relevantChangedFlags[2]) << "entityWide = 全部品が変わった扱い(安全側)";
		EXPECT_EQ(f.layer.BindCallCount(), 1u) << "Live なので作り直していない";
	}

	/** 親の Transform の変更(subtree)は結線済みの子孫へ Transform の変更として届く。関係する部品の無い親自身は結線しない。 */
	TEST(WorldBindingSubsystemTest, ParentTransformChangeReachesBoundDescendants)
	{
		Fixture f{};
		const EntityHandle parent{ f.world.CreateEntity("parent") };
		auto* parentTransform{ new TransformComponent() };
		f.world.GetEntity(parent)->AddComponent(parentTransform);
		f.world.NotifyEntityReady(parent);
		const EntityHandle child{ f.CreateReadyLightEntity("child", 1.0f) };
		ASSERT_TRUE(f.world.SetParent(child, parent));
		const EntityHandle grandchild{ f.CreateReadyLightEntity("grandchild", 2.0f) };
		ASSERT_TRUE(f.world.SetParent(grandchild, child));
		f.layer.changeAction = WorldBindingSubsystem::ChangeAction::Live;
		f.layer.ProcessBindRequests();
		ASSERT_TRUE(f.layer.IsBound(child));
		ASSERT_TRUE(f.layer.IsBound(grandchild));
		EXPECT_FALSE(f.layer.IsBound(parent)) << "関係する部品が無い";
		f.layer.changedKinds.clear();
		const uint64_t bindsBefore{ f.layer.BindCallCount() }; // 親(NotNeeded)・子・孫の 3 回

		parentTransform->SetLocalTransform(Vector3f{ 1.0f, 2.0f, 3.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		f.layer.ProcessBindRequests();
		ASSERT_EQ(f.layer.changedKinds.size(), 2u) << "子と孫の 2 件(親は結線されていない)";
		EXPECT_EQ(f.layer.changedKinds[0], ChangeKind::Transform);
		EXPECT_EQ(f.layer.changedKinds[1], ChangeKind::Transform);
		EXPECT_EQ(f.layer.BindCallCount(), bindsBefore) << "Live = 作り直さない";

		f.layer.changedKinds.clear();
		f.layer.ProcessBindRequests();
		EXPECT_TRUE(f.layer.changedKinds.empty()) << "変更が無ければ届かない";
	}
}
