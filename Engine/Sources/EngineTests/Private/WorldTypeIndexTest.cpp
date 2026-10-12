#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/ComponentTypeIndex.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/WorldObserver.h>
#include <ZnCore/Math/RandomStream.h>
#include <ZnCore/Reflection/Cast.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

// World の型索引(Docs/Design/WorldTypeIndex.md §7)。
// - 追加で祖先鎖の全型(具象 → 基底 → EntityComponent)の一覧に出る・追加順を保つ・墓石削除と安定な詰め
// - 遅延破棄は同期点まで出続け、Entity 破棄(子孫つき)で全コンポーネントが外れる
// - 走査中の追加(訪問される)・即時削除(飛ばされる)・観測者コールバック中の再入 AddComponent に耐える
// - 乱数で全走査(Entities() + Cast<T>)と集合一致する
// 慣例: fixture 無し・zen::World world{}・probe は .cpp 内に手書き ZEN_BEGIN_REFLECT_CLASS・破棄後の FlushPendingDestroys は明示。
using namespace zen;

namespace
{
	/** 3 段の probe(Derived → Base → EntityComponent)。ZNCLASS は付けない(HeaderTool の走査対象外 = 手書きの ZEN_BEGIN_REFLECT)。 */
	class TypeIndexProbeBase : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	};

	class TypeIndexProbeDerived final : public TypeIndexProbeBase
	{
		ZEN_REFLECT_BODY()
	};

	/** Base を共有する別の具象型(基底型の一覧に混ざることの検査)。 */
	class TypeIndexProbeSibling final : public TypeIndexProbeBase
	{
		ZEN_REFLECT_BODY()
	};

	/** どの World にも足さない型(未知の型の問い合わせ用)。 */
	class TypeIndexProbeUnknown final : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	};

	ZEN_BEGIN_REFLECT_CLASS(TypeIndexProbeBase)
		ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_END_REFLECT(TypeIndexProbeBase)

	ZEN_BEGIN_REFLECT_CLASS(TypeIndexProbeDerived)
		ZEN_REFLECT_SUPER(TypeIndexProbeBase)
	ZEN_END_REFLECT(TypeIndexProbeDerived)

	ZEN_BEGIN_REFLECT_CLASS(TypeIndexProbeSibling)
		ZEN_REFLECT_SUPER(TypeIndexProbeBase)
	ZEN_END_REFLECT(TypeIndexProbeSibling)

	ZEN_BEGIN_REFLECT_CLASS(TypeIndexProbeUnknown)
		ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_END_REFLECT(TypeIndexProbeUnknown)

	/** §7-11 の型数の下限(EngineTests にリンクされた EntityComponent 派生の登録型。実数 58(2026-10-12)より少し低く置く)。 */
	constexpr uint32_t kMinRegisteredComponentTypes{ 50 };

	template<typename T>
	T* Add(World& world, const EntityHandle id)
	{
		T* component{ new T() };
		world.GetEntity(id)->AddComponent(component);
		return component;
	}

	/** 索引の走査結果(追加順)。要素は参照しない(dangling の検出でも落ちないように)。 */
	template<typename T>
	[[nodiscard]] std::vector<T*> Collect(World& world)
	{
		std::vector<T*> out{};
		for (T* component : world.ComponentsOf<T>())
		{
			out.push_back(component);
		}
		return out;
	}

	template<typename T>
	[[nodiscard]] std::vector<T*> Collect(const ComponentRange<T>& range)
	{
		std::vector<T*> out{};
		for (T* component : range)
		{
			out.push_back(component);
		}
		return out;
	}

	/** 全走査(Entities() + Cast<T>)。索引の正解(集合として)。 */
	template<typename T>
	[[nodiscard]] std::vector<T*> FullScan(World& world)
	{
		std::vector<T*> out{};
		for (Entity& entity : world.Entities())
		{
			entity.ForEachComponent([&out](EntityComponent& component)
			{
				if (T* typed{ Cast<T>(&component) })
				{
					out.push_back(typed);
				}
			});
		}
		return out;
	}

	template<typename T>
	void ExpectIndexMatchesFullScan(World& world)
	{
		std::vector<T*> indexed{ Collect<T>(world) };
		std::vector<T*> scanned{ FullScan<T>(world) };
		EXPECT_EQ(world.ComponentCountOf<T>(), static_cast<uint32_t>(scanned.size()));
		EXPECT_EQ(world.ComponentsOf<T>().Count(), static_cast<uint32_t>(indexed.size()));
		std::sort(indexed.begin(), indexed.end());
		std::sort(scanned.begin(), scanned.end());
		EXPECT_EQ(indexed, scanned);
	}

	void ExpectAllIndexesMatchFullScan(World& world)
	{
		ExpectIndexMatchesFullScan<TypeIndexProbeDerived>(world);
		ExpectIndexMatchesFullScan<TypeIndexProbeSibling>(world);
		ExpectIndexMatchesFullScan<TypeIndexProbeBase>(world);
		ExpectIndexMatchesFullScan<TransformComponent>(world);
		ExpectIndexMatchesFullScan<EntityComponent>(world);
	}

	// §7-1: 追加で具象型・基底型・EntityComponent の一覧すべてに出る。別の具象型は基底型の一覧に混ざり、追加順で並ぶ。
	TEST(WorldTypeIndexTest, AddRegistersInConcreteBaseAndRootLists)
	{
		World world{};
		const EntityHandle a{ world.CreateEntity("a") };
		const EntityHandle b{ world.CreateEntity("b") };
		TypeIndexProbeDerived* d1{ Add<TypeIndexProbeDerived>(world, a) };
		TypeIndexProbeSibling* s1{ Add<TypeIndexProbeSibling>(world, b) };
		TypeIndexProbeDerived* d2{ Add<TypeIndexProbeDerived>(world, b) };

		EXPECT_EQ(Collect<TypeIndexProbeDerived>(world), (std::vector<TypeIndexProbeDerived*>{ d1, d2 }));
		EXPECT_EQ(Collect<TypeIndexProbeSibling>(world), (std::vector<TypeIndexProbeSibling*>{ s1 }));
		EXPECT_EQ(Collect<TypeIndexProbeBase>(world), (std::vector<TypeIndexProbeBase*>{ d1, s1, d2 }));
		EXPECT_EQ(Collect<EntityComponent>(world), (std::vector<EntityComponent*>{ d1, s1, d2 }));

		EXPECT_EQ(world.ComponentsOf<TypeIndexProbeBase>().Count(), 3u);
		EXPECT_EQ(world.ComponentCountOf<TypeIndexProbeDerived>(), 2u);
		EXPECT_EQ(world.ComponentCountOf<TypeIndexProbeSibling>(), 1u);
		EXPECT_EQ(world.ComponentsOf<TypeIndexProbeBase>().First(), d1);
		EXPECT_EQ(world.ComponentsOf<TypeIndexProbeSibling>().First(), s1);
		EXPECT_FALSE(world.ComponentsOf<TypeIndexProbeBase>().IsEmpty());

		// 型を値で受ける版は EntityComponent* で同じ並びを返す。
		std::vector<EntityComponent*> byType{};
		for (EntityComponent* component : world.ComponentsOf(TypeIndexProbeBase::StaticTypeInfo()))
		{
			byType.push_back(component);
		}
		EXPECT_EQ(byType, (std::vector<EntityComponent*>{ d1, s1, d2 }));
		EXPECT_EQ(world.ComponentsOf(TypeIndexProbeDerived::StaticTypeInfo()).Count(), 2u);
	}

	// §7-2: 即時削除で全一覧から消える。遅延削除は FlushPendingDestroys まで出続け、flush 後に消える。
	TEST(WorldTypeIndexTest, ImmediateRemoveLeavesAllLists_DeferredStaysUntilFlush)
	{
		World world{};
		const EntityHandle a{ world.CreateEntity("a") };
		TypeIndexProbeDerived* d1{ Add<TypeIndexProbeDerived>(world, a) };
		TypeIndexProbeDerived* d2{ Add<TypeIndexProbeDerived>(world, a) };

		world.GetEntity(a)->DestroyComponentImmediate(d1->GetComponentHandle());
		EXPECT_EQ(Collect<TypeIndexProbeDerived>(world), (std::vector<TypeIndexProbeDerived*>{ d2 }));
		EXPECT_EQ(Collect<TypeIndexProbeBase>(world), (std::vector<TypeIndexProbeBase*>{ d2 }));
		EXPECT_EQ(Collect<EntityComponent>(world), (std::vector<EntityComponent*>{ d2 }));
		EXPECT_EQ(world.ComponentCountOf<TypeIndexProbeDerived>(), 1u);

		world.GetEntity(a)->DestroyComponent(d2->GetComponentHandle()); // 遅延 = 同期点まで索引にも出続ける
		EXPECT_TRUE(world.HasPendingDestroys());
		EXPECT_EQ(Collect<TypeIndexProbeDerived>(world), (std::vector<TypeIndexProbeDerived*>{ d2 }));
		EXPECT_EQ(world.ComponentsOf<TypeIndexProbeBase>().First(), d2);
		EXPECT_EQ(world.GetEntity(a)->FindComponentByType<TypeIndexProbeDerived>(), d2); // FindComponentByType と同じ可視性

		world.FlushPendingDestroys();
		EXPECT_TRUE(world.ComponentsOf<TypeIndexProbeDerived>().IsEmpty());
		EXPECT_TRUE(world.ComponentsOf<TypeIndexProbeBase>().IsEmpty());
		EXPECT_TRUE(world.ComponentsOf<EntityComponent>().IsEmpty());
		EXPECT_EQ(world.ComponentsOf<TypeIndexProbeDerived>().First(), nullptr);
		EXPECT_EQ(world.ComponentCountOf<EntityComponent>(), 0u);
		EXPECT_TRUE(Collect<EntityComponent>(world).empty());
	}

	// §7-3: DestroyEntity(子孫つき)→ flush で、その Entity と子孫の全コンポーネントが消える。
	// (DestroyEntityImmediate の UnindexComponent を外すと Count / First / Collect が dangling を返して落ちる)
	TEST(WorldTypeIndexTest, DestroyEntityWithDescendantsUnindexesAllComponents)
	{
		World world{};
		const EntityHandle parent{ world.CreateEntity("parent") };
		const EntityHandle child{ world.CreateEntity("child") };
		const EntityHandle grandchild{ world.CreateEntity("grandchild") };
		const EntityHandle other{ world.CreateEntity("other") };
		world.SetParent(child, parent);
		world.SetParent(grandchild, child);

		Add<TypeIndexProbeDerived>(world, parent);
		Add<TransformComponent>(world, parent);
		Add<TypeIndexProbeSibling>(world, child);
		Add<TypeIndexProbeDerived>(world, grandchild);
		Add<TypeIndexProbeDerived>(world, grandchild);
		TypeIndexProbeDerived* survivor{ Add<TypeIndexProbeDerived>(world, other) };
		ASSERT_EQ(world.ComponentCountOf<EntityComponent>(), 6u);

		world.DestroyEntity(parent);
		EXPECT_EQ(world.ComponentCountOf<EntityComponent>(), 6u); // 同期点までは出続ける
		world.FlushPendingDestroys();

		EXPECT_EQ(Collect<TypeIndexProbeDerived>(world), (std::vector<TypeIndexProbeDerived*>{ survivor }));
		EXPECT_EQ(Collect<TypeIndexProbeBase>(world), (std::vector<TypeIndexProbeBase*>{ survivor }));
		EXPECT_EQ(Collect<EntityComponent>(world), (std::vector<EntityComponent*>{ survivor }));
		EXPECT_EQ(world.ComponentCountOf<TypeIndexProbeDerived>(), 1u);
		EXPECT_EQ(world.ComponentCountOf<TypeIndexProbeSibling>(), 0u);
		EXPECT_EQ(world.ComponentCountOf<TransformComponent>(), 0u);
		EXPECT_EQ(world.ComponentCountOf<EntityComponent>(), 1u);
		EXPECT_EQ(world.ComponentsOf<TypeIndexProbeSibling>().First(), nullptr);
		EXPECT_EQ(world.ComponentsOf<TransformComponent>().First(), nullptr);
		EXPECT_EQ(world.ComponentsOf<TypeIndexProbeDerived>().First(), survivor);

		// 即時版も同じ経路で外れる。
		world.DestroyEntityImmediate(other);
		EXPECT_TRUE(world.ComponentsOf<EntityComponent>().IsEmpty());
		EXPECT_EQ(world.ComponentsOf<TypeIndexProbeDerived>().First(), nullptr);
		EXPECT_TRUE(Collect<TypeIndexProbeDerived>(world).empty());
		EXPECT_EQ(world.ComponentCountOf<EntityComponent>(), 0u);
	}

	// §7-4: 順序。A, B, C を追加し B を削除 → A, C。D を追加 → A, C, D。詰めが起きる件数(数百)でも相対順と First() が保たれる。
	TEST(WorldTypeIndexTest, OrderIsPreservedAcrossRemoveReaddAndCompaction)
	{
		World world{};
		const EntityHandle a{ world.CreateEntity("a") };
		const EntityHandle b{ world.CreateEntity("b") };
		const EntityHandle c{ world.CreateEntity("c") };
		TypeIndexProbeDerived* compA{ Add<TypeIndexProbeDerived>(world, a) };
		TypeIndexProbeDerived* compB{ Add<TypeIndexProbeDerived>(world, b) };
		TypeIndexProbeDerived* compC{ Add<TypeIndexProbeDerived>(world, c) };

		world.GetEntity(b)->DestroyComponentImmediate(compB->GetComponentHandle());
		EXPECT_EQ(Collect<TypeIndexProbeDerived>(world), (std::vector<TypeIndexProbeDerived*>{ compA, compC }));
		TypeIndexProbeDerived* compD{ Add<TypeIndexProbeDerived>(world, b) };
		EXPECT_EQ(Collect<TypeIndexProbeDerived>(world), (std::vector<TypeIndexProbeDerived*>{ compA, compC, compD }));
		EXPECT_EQ(world.ComponentsOf<TypeIndexProbeDerived>().First(), compA);

		// 数百件: 3 個のうち 2 個を消す(墓石 > 生存 かつ 16 以上 で詰めが走る件数)。残りの相対順と First() は不変。
		World large{};
		std::vector<TypeIndexProbeDerived*> all{};
		std::vector<EntityHandle> owners{};
		for (int32_t i{ 0 }; i < 300; ++i)
		{
			owners.push_back(large.CreateEntity());
			all.push_back(Add<TypeIndexProbeDerived>(large, owners.back()));
		}
		std::vector<TypeIndexProbeDerived*> expected{};
		for (int32_t i{ 0 }; i < 300; ++i)
		{
			if (i % 3 == 0)
			{
				expected.push_back(all[static_cast<size_t>(i)]);
			}
			else
			{
				large.GetEntity(owners[static_cast<size_t>(i)])->DestroyComponent(all[static_cast<size_t>(i)]->GetComponentHandle());
			}
		}
		large.FlushPendingDestroys();
		EXPECT_EQ(large.ComponentCountOf<TypeIndexProbeDerived>(), 100u);
		EXPECT_LT(large.ComponentSlotCountOf<TypeIndexProbeDerived>(), 300u); // 詰めが少なくとも 1 回走った
		EXPECT_EQ(Collect<TypeIndexProbeDerived>(large), expected);
		EXPECT_EQ(Collect<TypeIndexProbeBase>(large), std::vector<TypeIndexProbeBase*>(expected.begin(), expected.end()));
		EXPECT_EQ(large.ComponentsOf<TypeIndexProbeDerived>().First(), expected.front());
		EXPECT_EQ(large.ComponentsOf<EntityComponent>().First(), expected.front());

		// 詰めの後の追加は末尾。
		TypeIndexProbeDerived* tail{ Add<TypeIndexProbeDerived>(large, owners[1]) };
		expected.push_back(tail);
		EXPECT_EQ(Collect<TypeIndexProbeDerived>(large), expected);
		EXPECT_EQ(Collect<EntityComponent>(large), std::vector<EntityComponent*>(expected.begin(), expected.end()));
	}

	// §7-5: 詰めの後に残った要素を削除しても dangling が無い(位置の書き直しの検査。壊れていれば UnindexComponent の
	// ZEN_CHECK が落ちるか、残りの一覧が期待と食い違う)。
	TEST(WorldTypeIndexTest, RemovingSurvivorsAfterCompactionKeepsListsConsistent)
	{
		World world{};
		std::vector<TypeIndexProbeDerived*> all{};
		std::vector<EntityHandle> owners{};
		for (int32_t i{ 0 }; i < 120; ++i)
		{
			owners.push_back(world.CreateEntity());
			all.push_back(Add<TypeIndexProbeDerived>(world, owners.back()));
		}
		std::vector<TypeIndexProbeDerived*> expected{};
		for (int32_t i{ 0 }; i < 120; ++i)
		{
			if (i % 4 == 0)
			{
				expected.push_back(all[static_cast<size_t>(i)]);
			}
			else
			{
				world.GetEntity(owners[static_cast<size_t>(i)])->DestroyComponentImmediate(all[static_cast<size_t>(i)]->GetComponentHandle());
			}
		}
		ASSERT_LT(world.ComponentSlotCountOf<TypeIndexProbeDerived>(), 120u); // 詰めが走った = 位置が書き直されている
		ASSERT_EQ(Collect<TypeIndexProbeDerived>(world), expected);

		// 残りを前後交互に 1 個ずつ消し、毎回一覧が期待どおりであること(途中でさらに詰めが走る)。
		bool fromFront{ true };
		while (!expected.empty())
		{
			TypeIndexProbeDerived* victim{ fromFront ? expected.front() : expected.back() };
			if (fromFront)
			{
				expected.erase(expected.begin());
			}
			else
			{
				expected.pop_back();
			}
			fromFront = !fromFront;
			world.GetEntity(victim->GetOwner())->DestroyComponentImmediate(victim->GetComponentHandle());
			ASSERT_EQ(Collect<TypeIndexProbeDerived>(world), expected);
			ASSERT_EQ(Collect<TypeIndexProbeBase>(world), std::vector<TypeIndexProbeBase*>(expected.begin(), expected.end()));
			ASSERT_EQ(world.ComponentCountOf<EntityComponent>(), static_cast<uint32_t>(expected.size()));
		}
		EXPECT_TRUE(world.ComponentsOf<TypeIndexProbeDerived>().IsEmpty());
		EXPECT_EQ(world.ComponentsOf<EntityComponent>().First(), nullptr);

		// 空になった一覧へ追加し直せる。
		TypeIndexProbeDerived* again{ Add<TypeIndexProbeDerived>(world, owners[0]) };
		EXPECT_EQ(world.ComponentsOf<TypeIndexProbeDerived>().First(), again);
		EXPECT_EQ(world.ComponentCountOf<TypeIndexProbeDerived>(), 1u);
	}

	// §7-6: 同型 2 個を 1 Entity に付けると 2 件出る(索引は個体ごと)。
	TEST(WorldTypeIndexTest, TwoSameTypeComponentsOnOneEntityYieldTwoEntries)
	{
		World world{};
		const EntityHandle a{ world.CreateEntity("a") };
		TypeIndexProbeDerived* d1{ Add<TypeIndexProbeDerived>(world, a) };
		TypeIndexProbeDerived* d2{ Add<TypeIndexProbeDerived>(world, a) };
		EXPECT_EQ(Collect<TypeIndexProbeDerived>(world), (std::vector<TypeIndexProbeDerived*>{ d1, d2 }));
		EXPECT_EQ(world.ComponentCountOf<TypeIndexProbeDerived>(), 2u);
		EXPECT_EQ(world.ComponentCountOf<TypeIndexProbeBase>(), 2u);
		EXPECT_EQ(world.ComponentCountOf<EntityComponent>(), 2u);
		EXPECT_EQ(d1->GetOwner(), d2->GetOwner());
	}

	// §7-7: World 未所属の Entity は索引に出ない(通知も無い現行どおり)。
	TEST(WorldTypeIndexTest, StandaloneEntityIsNotIndexed)
	{
		World world{};
		Entity standalone{};
		TypeIndexProbeDerived* component{ new TypeIndexProbeDerived() };
		standalone.AddComponent(component);
		EXPECT_EQ(component->GetWorld(), nullptr);
		EXPECT_TRUE(world.ComponentsOf<TypeIndexProbeDerived>().IsEmpty());
		EXPECT_TRUE(world.ComponentsOf<EntityComponent>().IsEmpty());
		EXPECT_EQ(world.IndexedComponentTypeCount(), 0u);
		standalone.DestroyComponent(component->GetComponentHandle()); // 未所属は即時。World の索引は触らない
		EXPECT_EQ(world.IndexedComponentTypeCount(), 0u);
	}

	/** OnComponentAdded の中で同じ Entity に別のコンポーネントを足す観測者(ScriptHost の RequireComponent 解決の形)。 */
	struct ReentrantAddObserver final : WorldObserver
	{
		World* world{ nullptr };
		std::vector<EntityComponent*> seen{};
		std::vector<bool> wasIndexedWhenNotified{};

		void OnComponentAdded(EntityHandle, Entity& entity, EntityComponent& component) override
		{
			seen.push_back(&component);
			// コールバックの中では既に索引に居る(FindComponentByType と同じ可視性)。
			bool found{ false };
			for (EntityComponent* indexed : world->ComponentsOf<EntityComponent>())
			{
				found = found || indexed == &component;
			}
			wasIndexedWhenNotified.push_back(found);
			if (Cast<TypeIndexProbeDerived>(&component) != nullptr)
			{
				entity.AddComponent(new TypeIndexProbeSibling()); // 再入(Sibling には再入しないので有限)
			}
		}
	};

	// §7-8: 観測者の OnComponentAdded の中で別コンポーネントを AddComponent しても両方が索引に入り、落ちない。
	TEST(WorldTypeIndexTest, ReentrantAddInsideOnComponentAddedIndexesBoth)
	{
		World world{};
		ReentrantAddObserver observer{};
		observer.world = &world;
		world.AddObserver(observer);

		const EntityHandle a{ world.CreateEntity("a") };
		TypeIndexProbeDerived* derived{ Add<TypeIndexProbeDerived>(world, a) };
		TypeIndexProbeSibling* sibling{ world.GetEntity(a)->FindComponentByType<TypeIndexProbeSibling>() };
		ASSERT_NE(sibling, nullptr);

		EXPECT_EQ(observer.seen, (std::vector<EntityComponent*>{ derived, sibling })); // 足した側の通知は入れ子で先に配られる
		EXPECT_EQ(observer.wasIndexedWhenNotified, (std::vector<bool>{ true, true }));
		EXPECT_EQ(Collect<TypeIndexProbeBase>(world), (std::vector<TypeIndexProbeBase*>{ derived, sibling }));
		EXPECT_EQ(Collect<EntityComponent>(world), (std::vector<EntityComponent*>{ derived, sibling }));
		EXPECT_EQ(world.ComponentCountOf<TypeIndexProbeDerived>(), 1u);
		EXPECT_EQ(world.ComponentCountOf<TypeIndexProbeSibling>(), 1u);

		world.RemoveObserver(observer);
	}

	// §7-9: 走査中に同型を追加しても落ちない(訪問される)。走査中に別要素を即時削除しても落ちない(飛ばされる)。
	//       遅延削除は走査中も出続ける。
	TEST(WorldTypeIndexTest, MutationDuringIterationIsTolerated)
	{
		World world{};
		const EntityHandle a{ world.CreateEntity("a") };
		const EntityHandle b{ world.CreateEntity("b") };
		TypeIndexProbeDerived* d1{ Add<TypeIndexProbeDerived>(world, a) };
		TypeIndexProbeDerived* d2{ Add<TypeIndexProbeDerived>(world, b) };

		// 走査中の追加 = 末尾に付き、その走査で訪問される。
		std::vector<TypeIndexProbeDerived*> visited{};
		TypeIndexProbeDerived* d3{ nullptr };
		for (TypeIndexProbeDerived* component : world.ComponentsOf<TypeIndexProbeDerived>())
		{
			visited.push_back(component);
			if (component == d1)
			{
				d3 = Add<TypeIndexProbeDerived>(world, b);
			}
		}
		EXPECT_EQ(visited, (std::vector<TypeIndexProbeDerived*>{ d1, d2, d3 }));

		// 走査中の即時削除 = 墓石になり飛ばされる(壊れないだけで、許可ではない)。
		visited.clear();
		for (TypeIndexProbeDerived* component : world.ComponentsOf<TypeIndexProbeDerived>())
		{
			visited.push_back(component);
			if (component == d1)
			{
				world.GetEntity(b)->DestroyComponentImmediate(d3->GetComponentHandle());
			}
		}
		EXPECT_EQ(visited, (std::vector<TypeIndexProbeDerived*>{ d1, d2 }));
		EXPECT_EQ(world.ComponentCountOf<TypeIndexProbeDerived>(), 2u);
		EXPECT_EQ(world.ComponentSlotCountOf<TypeIndexProbeDerived>(), 3u); // 墓石 1(16 未満は詰めない)

		// 走査中の遅延削除 = 同期点まで出続ける(訪問される)。
		visited.clear();
		for (TypeIndexProbeDerived* component : world.ComponentsOf<TypeIndexProbeDerived>())
		{
			visited.push_back(component);
			if (component == d1)
			{
				world.GetEntity(b)->DestroyComponent(d2->GetComponentHandle());
			}
		}
		EXPECT_EQ(visited, (std::vector<TypeIndexProbeDerived*>{ d1, d2 }));
		world.FlushPendingDestroys();
		EXPECT_EQ(Collect<TypeIndexProbeDerived>(world), (std::vector<TypeIndexProbeDerived*>{ d1 }));

		// 基底型の走査中に派生型を追加しても訪問される。
		std::vector<TypeIndexProbeBase*> visitedBase{};
		TypeIndexProbeSibling* s1{ nullptr };
		for (TypeIndexProbeBase* component : world.ComponentsOf<TypeIndexProbeBase>())
		{
			visitedBase.push_back(component);
			if (s1 == nullptr)
			{
				s1 = Add<TypeIndexProbeSibling>(world, a);
			}
		}
		EXPECT_EQ(visitedBase, (std::vector<TypeIndexProbeBase*>{ d1, s1 }));
	}

	// §7-10: 未知の型の問い合わせは空(map に挿入しない)。
	TEST(WorldTypeIndexTest, UnknownTypeQueryIsEmptyAndDoesNotInsert)
	{
		World world{};
		const EntityHandle a{ world.CreateEntity("a") };
		Add<TypeIndexProbeDerived>(world, a);
		const uint32_t before{ world.IndexedComponentTypeCount() };
		EXPECT_EQ(before, 3u); // Derived / Base / EntityComponent

		const ComponentRange<TypeIndexProbeUnknown> range{ world.ComponentsOf<TypeIndexProbeUnknown>() };
		EXPECT_TRUE(range.IsEmpty());
		EXPECT_EQ(range.Count(), 0u);
		EXPECT_EQ(range.First(), nullptr);
		int32_t visits{ 0 };
		for (TypeIndexProbeUnknown* component : range)
		{
			(void)component;
			++visits;
		}
		EXPECT_EQ(visits, 0);
		EXPECT_EQ(world.ComponentCountOf<TypeIndexProbeUnknown>(), 0u);
		EXPECT_EQ(world.ComponentSlotCountOf<TypeIndexProbeUnknown>(), 0u);
		EXPECT_TRUE(world.ComponentsOf(TypeIndexProbeUnknown::StaticTypeInfo()).IsEmpty());
		EXPECT_EQ(world.IndexedComponentTypeCount(), before); // 問い合わせでは増えない

		// 既知になるのは追加されたとき。
		const EntityHandle b{ world.CreateEntity("b") };
		Add<TypeIndexProbeUnknown>(world, b);
		EXPECT_EQ(world.IndexedComponentTypeCount(), before + 1u);
		EXPECT_EQ(world.ComponentCountOf<TypeIndexProbeUnknown>(), 1u);

		// 契約の例外(ComponentRange のコメント / 設計書 §4.5): 索引に無い型で先に取った Range は静的な空の一覧を指し続け、
		// 追加後も空のまま。取り直した Range で初めて見える。
		EXPECT_TRUE(range.IsEmpty());
		EXPECT_EQ(range.Count(), 0u);
		EXPECT_EQ(range.First(), nullptr);
		EXPECT_TRUE(Collect(range).empty());
		EXPECT_EQ(world.ComponentsOf<TypeIndexProbeUnknown>().Count(), 1u);
		EXPECT_EQ(Collect<TypeIndexProbeUnknown>(world).size(), 1u);
	}

	// §7-11: TypeRegistry の全 EntityComponent 派生型の深さが kMaxTypeDepth 未満で、鎖が EntityComponent に到達する。
	//        対象は **この exe(EngineTests)にリンクされて登録された型**だけ(Engine / EditorRuntime / RenderIntegration /
	//        PhysicsIntegration。Camera / NavigationIntegration / Scripting / WorldPartition の型は見ない)。それらのモジュールの型は
	//        自分のテスト exe で最初の AddComponent 時に World::IndexComponent の ZEN_CHECK(全構成で有効)が止める。
	//        型数の下限は登録の欠落(モジュールが丸ごと抜けた等)に気付くためのもので、実数(2026-10-12 時点 58)より少し低く置く。
	TEST(WorldTypeIndexTest, AllRegisteredComponentTypesAreWithinDepthLimitAndReachRoot)
	{
		const TypeInfo& root{ EntityComponent::StaticTypeInfo() };
		uint32_t componentTypes{ 0 };
		uint32_t maxDepth{ 0 };
		for (const TypeInfo* type : TypeRegistry::Get().GetAllTypes())
		{
			if (type == nullptr || !type->IsChildOf(root))
			{
				continue;
			}
			++componentTypes;
			uint32_t depth{ 0 };
			const TypeInfo* last{ type };
			for (const TypeInfo* super{ type->GetSuper() }; super != nullptr; super = super->GetSuper())
			{
				++depth;
				last = super;
			}
			const char* name{ reinterpret_cast<const char*>(type->GetName()) };
			EXPECT_LT(depth, EntityComponent::kMaxTypeDepth) << name;
			EXPECT_EQ(last, &root) << name;
			maxDepth = (std::max)(maxDepth, depth);
		}
		std::printf("[WorldTypeIndexTest] registered EntityComponent types: %u (max depth %u)\n", componentTypes, maxDepth); // ログは ASCII(CP932 の端末で化けない)
		EXPECT_GE(componentTypes, kMinRegisteredComponentTypes); // 登録の欠落の検出(実数より少し低い下限。上のコメント)
		EXPECT_GE(maxDepth, 2u);                                  // 3 段の probe が登録されている
	}

	// §7-12: 乱数で追加・削除・破棄・flush を混ぜ、各型の一覧が全走査(Entities() + Cast<T>)の結果と集合として一致する。
	TEST(WorldTypeIndexTest, RandomizedMutationsMatchFullScan)
	{
		World world{};
		RandomStream random{ 0x7E57C0DEu };
		std::vector<EntityHandle> entities{};
		uint32_t verifications{ 0 };

		auto pickEntity{ [&]() -> Entity*
		{
			if (entities.empty())
			{
				return nullptr;
			}
			const EntityHandle id{ entities[random.NextU32() % entities.size()] };
			return world.GetEntity(id); // 失効ハンドル(遅延破棄済み)は nullptr
		} };

		for (int32_t step{ 0 }; step < 4000; ++step)
		{
			const uint32_t roll{ random.NextU32() % 100u };
			if (roll < 22u || entities.empty())
			{
				const EntityHandle id{ world.CreateEntity() };
				if (!entities.empty() && random.NextU32() % 3u == 0u)
				{
					world.SetParent(id, entities[random.NextU32() % entities.size()]); // 子孫つきの破棄も混ぜる
				}
				entities.push_back(id);
			}
			else if (roll < 62u)
			{
				if (Entity* entity{ pickEntity() })
				{
					switch (random.NextU32() % 4u)
					{
					case 0u: entity->AddComponent(new TypeIndexProbeDerived()); break;
					case 1u: entity->AddComponent(new TypeIndexProbeSibling()); break;
					case 2u: entity->AddComponent(new TypeIndexProbeBase()); break;
					default: entity->AddComponent(new TransformComponent()); break;
					}
				}
			}
			else if (roll < 78u)
			{
				if (Entity* entity{ pickEntity() })
				{
					std::vector<ComponentHandle> handles{};
					entity->ForEachComponent([&handles](EntityComponent& component) { handles.push_back(component.GetComponentHandle()); });
					if (!handles.empty())
					{
						const ComponentHandle victim{ handles[random.NextU32() % handles.size()] };
						if (random.NextU32() % 2u == 0u)
						{
							entity->DestroyComponent(victim); // 遅延
						}
						else
						{
							entity->DestroyComponentImmediate(victim); // 即時(走査中ではない)
						}
					}
				}
			}
			else if (roll < 88u)
			{
				if (Entity* entity{ pickEntity() })
				{
					if (random.NextU32() % 2u == 0u)
					{
						world.DestroyEntity(entity->GetId());
					}
					else
					{
						world.DestroyEntityImmediate(entity->GetId());
					}
				}
			}
			else
			{
				if (random.NextU32() % 2u == 0u)
				{
					world.FlushPendingDestroys();
					std::erase_if(entities, [&world](const EntityHandle id) { return world.GetEntity(id) == nullptr; });
				}
				ExpectAllIndexesMatchFullScan(world); // flush 前(遅延破棄が出続ける状態)でも一致する
				++verifications;
			}
		}
		world.FlushPendingDestroys();
		ExpectAllIndexesMatchFullScan(world);
		EXPECT_GT(verifications, 100u);

		// 全部消すと全一覧が空になる。
		for (const EntityHandle id : entities)
		{
			world.DestroyEntity(id);
		}
		world.FlushPendingDestroys();
		EXPECT_TRUE(world.ComponentsOf<EntityComponent>().IsEmpty());
		EXPECT_EQ(world.ComponentCountOf<TypeIndexProbeBase>(), 0u);
		EXPECT_EQ(world.ComponentCountOf<TransformComponent>(), 0u);
		EXPECT_TRUE(world.Entities().empty());
	}

	// §7-13: 順序の仕様 = 追加順。Entity A → B を生成し B → A の順に追加すると First() は B。削除して再追加した個体は末尾。
	//        slot の再利用(Entity を 65 個以上消してから生成)後も追加順。
	TEST(WorldTypeIndexTest, OrderIsAddOrderNotEntitySlotOrder)
	{
		World world{};
		const EntityHandle a{ world.CreateEntity("a") };
		const EntityHandle b{ world.CreateEntity("b") };
		TypeIndexProbeDerived* onB{ Add<TypeIndexProbeDerived>(world, b) };
		TypeIndexProbeDerived* onA{ Add<TypeIndexProbeDerived>(world, a) };
		EXPECT_EQ(world.ComponentsOf<TypeIndexProbeDerived>().First(), onB);
		EXPECT_EQ(Collect<TypeIndexProbeDerived>(world), (std::vector<TypeIndexProbeDerived*>{ onB, onA }));

		// 削除 → 再追加は末尾。
		world.GetEntity(b)->DestroyComponent(onB->GetComponentHandle());
		world.FlushPendingDestroys();
		TypeIndexProbeDerived* onBAgain{ Add<TypeIndexProbeDerived>(world, b) };
		EXPECT_EQ(Collect<TypeIndexProbeDerived>(world), (std::vector<TypeIndexProbeDerived*>{ onA, onBAgain }));
		EXPECT_EQ(world.ComponentsOf<TypeIndexProbeDerived>().First(), onA);

		// slot の再利用: 一時 Entity を 80 個作って消すと、以後の生成は空き index を再利用する(slot_map は 64 個を超えてから再利用)。
		std::vector<EntityHandle> temps{};
		uint32_t maxTempIndex{ 0 };
		for (int32_t i{ 0 }; i < 80; ++i)
		{
			temps.push_back(world.CreateEntity());
			maxTempIndex = (std::max)(maxTempIndex, EntityHandle::toIndex(temps.back()));
		}
		for (const EntityHandle temp : temps)
		{
			world.DestroyEntity(temp);
		}
		world.FlushPendingDestroys();
		const EntityHandle c{ world.CreateEntity("c") };
		EXPECT_LE(EntityHandle::toIndex(c), maxTempIndex); // 再利用された slot(index は一時 Entity の範囲)
		TypeIndexProbeDerived* onC{ Add<TypeIndexProbeDerived>(world, c) };
		TypeIndexProbeDerived* onA2{ Add<TypeIndexProbeDerived>(world, a) };
		EXPECT_EQ(Collect<TypeIndexProbeDerived>(world), (std::vector<TypeIndexProbeDerived*>{ onA, onBAgain, onC, onA2 }));
		EXPECT_EQ(Collect<EntityComponent>(world), (std::vector<EntityComponent*>{ onA, onBAgain, onC, onA2 }));
	}

	// §7-14: Range を抱えたまま大量削除(墓石 > 生存数)→ Range 破棄 → FlushPendingDestroys で詰まる(スロット数 == 生存数)。
	//        headless で同期点を呼ばない場合は次の追加で詰まる。
	TEST(WorldTypeIndexTest, TombstonesAreCompactedAfterRangeIsReleased)
	{
		World world{};
		std::vector<TypeIndexProbeDerived*> all{};
		for (int32_t i{ 0 }; i < 60; ++i)
		{
			all.push_back(Add<TypeIndexProbeDerived>(world, world.CreateEntity()));
		}
		std::vector<TypeIndexProbeDerived*> expected(all.begin() + 45, all.end());
		{
			const ComponentRange<TypeIndexProbeDerived> held{ world.ComponentsOf<TypeIndexProbeDerived>() };
			for (int32_t i{ 0 }; i < 45; ++i)
			{
				world.GetEntity(all[static_cast<size_t>(i)]->GetOwner())->DestroyComponent(all[static_cast<size_t>(i)]->GetComponentHandle());
			}
			world.FlushPendingDestroys(); // Range 保持中 = 詰めは見送られる(墓石が残る)
			EXPECT_EQ(held.Count(), 15u);
			EXPECT_EQ(world.ComponentSlotCountOf<TypeIndexProbeDerived>(), 60u);
			EXPECT_EQ(Collect(held), expected); // 保持中の走査は生存だけを返す
			EXPECT_EQ(held.First(), expected.front());
		}
		world.FlushPendingDestroys(); // キューは空。Range が消えた後の同期点で回収される
		EXPECT_EQ(world.ComponentSlotCountOf<TypeIndexProbeDerived>(), 15u);
		EXPECT_EQ(world.ComponentCountOf<TypeIndexProbeDerived>(), 15u);
		EXPECT_EQ(Collect<TypeIndexProbeDerived>(world), expected);
		EXPECT_EQ(world.ComponentsOf<TypeIndexProbeDerived>().First(), expected.front());

		// 詰めで位置が書き直されているので、その後の削除も正しい要素を外す。
		TypeIndexProbeDerived* victim{ expected[3] };
		expected.erase(expected.begin() + 3);
		world.GetEntity(victim->GetOwner())->DestroyComponentImmediate(victim->GetComponentHandle());
		EXPECT_EQ(Collect<TypeIndexProbeDerived>(world), expected);

		// headless: 同期点を呼ばず、次の追加(IndexComponent)で詰まる。
		World headless{};
		std::vector<TypeIndexProbeDerived*> allHeadless{};
		for (int32_t i{ 0 }; i < 60; ++i)
		{
			allHeadless.push_back(Add<TypeIndexProbeDerived>(headless, headless.CreateEntity()));
		}
		std::vector<TypeIndexProbeDerived*> expectedHeadless(allHeadless.begin() + 45, allHeadless.end());
		{
			const ComponentRange<TypeIndexProbeDerived> held{ headless.ComponentsOf<TypeIndexProbeDerived>() };
			for (int32_t i{ 0 }; i < 45; ++i)
			{
				headless.GetEntity(allHeadless[static_cast<size_t>(i)]->GetOwner())->DestroyComponent(allHeadless[static_cast<size_t>(i)]->GetComponentHandle());
			}
			headless.FlushPendingDestroys();
			EXPECT_EQ(headless.ComponentSlotCountOf<TypeIndexProbeDerived>(), 60u);
		}
		TypeIndexProbeDerived* appended{ Add<TypeIndexProbeDerived>(headless, headless.CreateEntity()) };
		expectedHeadless.push_back(appended);
		EXPECT_EQ(headless.ComponentSlotCountOf<TypeIndexProbeDerived>(), 16u); // 15 + 追加 1(追加の前に詰まった)
		EXPECT_EQ(Collect<TypeIndexProbeDerived>(headless), expectedHeadless);
		// 詰め後に足した個体の位置も正しい。
		headless.GetEntity(appended->GetOwner())->DestroyComponentImmediate(appended->GetComponentHandle());
		expectedHeadless.pop_back();
		EXPECT_EQ(Collect<TypeIndexProbeDerived>(headless), expectedHeadless);
	}

	// §7-15(判定だけ): 「Entity 単位の呼び手」の判定 component == owner->FindComponentByType<T>() が真になるのは、
	// 同型 2 個を 1 Entity に付けたとき索引順で先の個体だけ。基底型で引いても同じ個体を選ぶ。
	TEST(WorldTypeIndexTest, EntityUnitCallerSelectsFirstInstancePerEntity)
	{
		World world{};
		const EntityHandle a{ world.CreateEntity("a") };
		TypeIndexProbeDerived* d1{ Add<TypeIndexProbeDerived>(world, a) };
		TypeIndexProbeDerived* d2{ Add<TypeIndexProbeDerived>(world, a) };
		const EntityHandle b{ world.CreateEntity("b") };
		TypeIndexProbeSibling* s1{ Add<TypeIndexProbeSibling>(world, b) }; // 逆順: 基底で引くと Sibling が先
		TypeIndexProbeDerived* d3{ Add<TypeIndexProbeDerived>(world, b) };

		std::vector<TypeIndexProbeDerived*> firstPerEntity{};
		for (TypeIndexProbeDerived* component : world.ComponentsOf<TypeIndexProbeDerived>())
		{
			Entity* owner{ world.GetEntity(component->GetOwner()) };
			ASSERT_NE(owner, nullptr);
			if (component == owner->FindComponentByType<TypeIndexProbeDerived>())
			{
				firstPerEntity.push_back(component);
			}
		}
		EXPECT_EQ(firstPerEntity, (std::vector<TypeIndexProbeDerived*>{ d1, d3 }));
		(void)d2;

		std::vector<TypeIndexProbeBase*> firstBasePerEntity{};
		for (TypeIndexProbeBase* component : world.ComponentsOf<TypeIndexProbeBase>())
		{
			Entity* owner{ world.GetEntity(component->GetOwner()) };
			ASSERT_NE(owner, nullptr);
			if (component == owner->FindComponentByType<TypeIndexProbeBase>())
			{
				firstBasePerEntity.push_back(component);
			}
		}
		EXPECT_EQ(firstBasePerEntity, (std::vector<TypeIndexProbeBase*>{ d1, s1 }));
	}

	// D10: Entities() は読み取り専用 view(範囲 for・items()・size()・get()・contains())。非 const の Entity& で回せる。
	TEST(WorldTypeIndexTest, EntitiesViewSupportsReadOnlyOperations)
	{
		World world{};
		const EntityHandle a{ world.CreateEntity("a") };
		const EntityHandle b{ world.CreateEntity("b") };

		uint32_t visited{ 0 };
		for (Entity& entity : world.Entities())
		{
			entity.SetName(entity.GetName() + "!"); // 要素は書ける(消せないだけ)
			++visited;
		}
		EXPECT_EQ(visited, 2u);
		EXPECT_EQ(world.GetEntity(a)->GetName(), "a!");
		EXPECT_EQ(world.Entities().size(), 2u);
		EXPECT_FALSE(world.Entities().empty());
		EXPECT_EQ(world.Entities().get(a), world.GetEntity(a));
		EXPECT_TRUE(world.Entities().contains(b));
		EXPECT_FALSE(world.Entities().contains(EntityHandle{}));

		std::vector<EntityHandle> keys{};
		for (const auto& kv : world.Entities().items())
		{
			keys.push_back(kv.first);
			EXPECT_EQ(&kv.second.get(), world.GetEntity(kv.first));
		}
		EXPECT_EQ(keys, (std::vector<EntityHandle>{ a, b }));

		const World& constWorld{ world };
		visited = 0;
		for (const Entity& entity : constWorld.Entities())
		{
			EXPECT_FALSE(entity.GetName().empty());
			++visited;
		}
		EXPECT_EQ(visited, 2u);
		EXPECT_EQ(constWorld.Entities().get(b), constWorld.GetEntity(b));
		EXPECT_EQ(constWorld.Entities().size(), 2u);

		world.DestroyEntity(a);
		world.FlushPendingDestroys();
		EXPECT_EQ(world.Entities().size(), 1u);
		EXPECT_EQ(world.Entities().get(a), nullptr);
	}

#if GTEST_HAS_DEATH_TEST
	// death test の子で走らせる 3 経路(関数に出す = EXPECT_EXIT のマクロ引数に波括弧を入れない)。検査が効いていなければ
	// std::exit(0) まで進み、ExitedWithCode(3)(abort)を期待する親が落ちる = 所属検査を外すとテストが落ちる。
	void MoveConstructFromWorldOwnedEntity()
	{
		World world{};
		const EntityHandle a{ world.CreateEntity("a") };
		Add<TypeIndexProbeDerived>(world, a);
		Entity moved{ std::move(*world.GetEntity(a)) };
		(void)moved;
		std::exit(0);
	}

	void MoveAssignIntoWorldOwnedEntity()
	{
		World world{};
		const EntityHandle a{ world.CreateEntity("a") };
		Add<TypeIndexProbeDerived>(world, a);
		*world.GetEntity(a) = Entity{};
		std::exit(0);
	}

	void MoveAssignFromWorldOwnedEntity()
	{
		World world{};
		const EntityHandle a{ world.CreateEntity("a") };
		Add<TypeIndexProbeDerived>(world, a);
		Entity target{};
		target = std::move(*world.GetEntity(a));
		std::exit(0);
	}

	// §7-16(D10): 単体構築(World 未所属)の Entity 同士は move できる。World 所属の Entity を move 構築の元にする・
	//        World 所属の Entity へ move 代入する・World 所属の Entity を move 代入の元にする、の 3 経路は ZEN_CHECK で止まる
	//        (abort = 終了コード 3。CoreTests/UnattendedDeathTest.cpp と同じ形)。
	// §7-17: コンポーネントの値を複製・代入しても identity(ハンドル・所属・索引内の位置)は持ち込まれない。
	// 退避した値を詰めの後に書き戻すと索引位置が古い値に巻き戻る、という経路(Codex 実装レビュー 1 巡目)を塞ぐ。
	// EntityComponent のコピー/ムーブ演算子を暗黙(= default)に戻すと、最後の DestroyComponentImmediate が位置の ZEN_CHECK に当たる。
	TEST(WorldTypeIndexTest, CopyingAComponentValueDoesNotCarryIdentityOrIndexPosition)
	{
		World world{};
		std::vector<EntityHandle> owners{};
		std::vector<TypeIndexProbeBase*> all{};
		for (int32_t i{ 0 }; i < 32; ++i)
		{
			owners.push_back(world.CreateEntity());
			all.push_back(Add<TypeIndexProbeBase>(world, owners.back()));
		}
		TypeIndexProbeBase* last{ all.back() };
		const ComponentHandle lastHandle{ last->GetComponentHandle() };

		// 値の複製は identity を持たない(ハンドル無効・World 未所属)。
		const TypeIndexProbeBase saved{ *last };
		EXPECT_FALSE(saved.GetComponentHandle().IsValid());
		EXPECT_EQ(saved.GetWorld(), nullptr);
		EXPECT_EQ(saved.GetOwner(), EntityHandle{}); // 未所属 = 無効 id(raw 0)

		// 先頭 17 個を即時削除 → 墓石 17 > 生存 15(かつ 16 以上)で詰めが走り、last の位置は 31 → 14 に動く。
		for (int32_t i{ 0 }; i < 17; ++i)
		{
			world.GetEntity(owners[static_cast<size_t>(i)])->DestroyComponentImmediate(all[static_cast<size_t>(i)]->GetComponentHandle());
		}
		ASSERT_EQ(world.ComponentSlotCountOf<TypeIndexProbeBase>(), 15u);
		ASSERT_EQ(world.ComponentsOf<TypeIndexProbeBase>().Count(), 15u);

		// 退避した値を書き戻しても identity は元のまま(索引位置も巻き戻らない)。
		*last = saved;
		EXPECT_EQ(last->GetComponentHandle(), lastHandle);
		EXPECT_EQ(last->GetWorld(), &world);
		EXPECT_EQ(last->GetOwner(), owners.back());
		ExpectAllIndexesMatchFullScan(world);

		// 書き戻した個体を消しても索引は壊れない(位置が巻き戻っていればここで ZEN_CHECK に当たる)。
		world.GetEntity(owners.back())->DestroyComponentImmediate(lastHandle);
		EXPECT_EQ(world.ComponentCountOf<TypeIndexProbeBase>(), 14u);
		ExpectAllIndexesMatchFullScan(world);

		// ムーブ構築・ムーブ代入も同じ(identity は移らない)。
		TypeIndexProbeBase moved{ std::move(*all[20]) };
		EXPECT_FALSE(moved.GetComponentHandle().IsValid());
		EXPECT_EQ(all[20]->GetWorld(), &world);
		*all[21] = std::move(moved);
		EXPECT_EQ(all[21]->GetOwner(), owners[21]);
		ExpectAllIndexesMatchFullScan(world);
	}

	TEST(WorldTypeIndexDeathTest, StandaloneEntitiesMoveButWorldOwnedEntitiesAreRejected)
	{
		GTEST_FLAG_SET(death_test_style, "threadsafe"); // 子は exe の再実行から始める(スレッドのある exe の慣例)

		// 単体構築の Entity 同士の move は従来どおり可(コンポーネントの所有も移る)。
		Entity source{};
		TypeIndexProbeDerived* component{ new TypeIndexProbeDerived() };
		source.AddComponent(component);
		Entity constructed{ std::move(source) };
		EXPECT_EQ(constructed.FindComponentByType<TypeIndexProbeDerived>(), component);
		Entity assigned{};
		assigned = std::move(constructed);
		EXPECT_EQ(assigned.FindComponentByType<TypeIndexProbeDerived>(), component);
		EXPECT_EQ(assigned.FindComponentByType<TypeIndexProbeBase>(), component); // 早期終了版の FindComponentByType も同じ個体

		EXPECT_EXIT(MoveConstructFromWorldOwnedEntity(), ::testing::ExitedWithCode(3),
			"\\[Check\\] Expression: other\\._world == nullptr");
		EXPECT_EXIT(MoveAssignIntoWorldOwnedEntity(), ::testing::ExitedWithCode(3),
			"\\[Check\\] Expression: _world == nullptr && other\\._world == nullptr");
		EXPECT_EXIT(MoveAssignFromWorldOwnedEntity(), ::testing::ExitedWithCode(3),
			"\\[Check\\] Expression: _world == nullptr && other\\._world == nullptr");
	}
#endif
}
