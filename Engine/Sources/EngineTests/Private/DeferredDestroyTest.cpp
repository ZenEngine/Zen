#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/WorldObserver.h>
#include <gtest/gtest.h>

#include <string>
#include <vector>

// 遅延破棄(Docs/Design/DeferredDestroy.md)の意味論の検証。
// - 要求から同期点(World::FlushPendingDestroys)までは対象が完全に生きている(引ける・走査に出る・通知なし)
// - 通知と実破棄は同期点で要求順に起きる
// - 反復中/コールバック中の破棄要求が、手元のポインタと走査を壊さない(導入の動機)
// - 即時 API(*Immediate)は従来どおりその場で壊す
namespace
{
	struct RecordingObserver final : zen::WorldObserver
	{
		std::vector<std::string> events;

		void OnEntityDestroyed(zen::EntityHandle, zen::Entity& entity) override
		{
			events.push_back("destroy:" + entity.GetName());
		}
		void OnComponentRemoving(zen::EntityHandle, zen::Entity& entity, zen::EntityComponent&) override
		{
			events.push_back("remove:" + entity.GetName());
		}
	};

	/** 破棄通知の中で、別の entity の破棄を要求する観測者(連鎖破棄)。 */
	struct ChainingObserver final : zen::WorldObserver
	{
		zen::World* world{ nullptr };
		zen::EntityHandle next{};
		std::vector<std::string> events;

		void OnEntityDestroyed(zen::EntityHandle, zen::Entity& entity) override
		{
			events.push_back("destroy:" + entity.GetName());
			if (world != nullptr && world->GetEntity(next) != nullptr)
			{
				world->DestroyEntity(next); // コールバック中の「要求」は許可(キューへ積まれるだけ)
			}
		}
	};

	TEST(DeferredDestroyTest, EntityStaysFullyAliveUntilFlush)
	{
		zen::World world{};
		RecordingObserver observer{};
		world.AddObserver(observer);

		const zen::EntityHandle id{ world.CreateEntity("e") };
		zen::Entity* before{ world.GetEntity(id) };
		ASSERT_NE(before, nullptr);

		world.DestroyEntity(id);

		// 同期点までは完全に生きている: 同じポインタで引け、ルートにも残り、通知も飛んでいない。
		EXPECT_TRUE(world.HasPendingDestroys());
		EXPECT_EQ(world.GetEntity(id), before);
		EXPECT_EQ(world.Roots().size(), 1u);
		EXPECT_TRUE(observer.events.empty());
		before->SetName("renamed"); // 手元のポインタで触ってよい

		world.FlushPendingDestroys();

		EXPECT_FALSE(world.HasPendingDestroys());
		EXPECT_EQ(world.GetEntity(id), nullptr);
		EXPECT_TRUE(world.Roots().empty());
		ASSERT_EQ(observer.events.size(), 1u);
		EXPECT_EQ(observer.events[0], "destroy:renamed"); // 通知は同期点(その時点の状態が読める)

		world.RemoveObserver(observer);
	}

	TEST(DeferredDestroyTest, DuplicateAndStaleRequestsAreNoOps)
	{
		zen::World world{};
		RecordingObserver observer{};
		world.AddObserver(observer);

		const zen::EntityHandle parent{ world.CreateEntity("parent") };
		const zen::EntityHandle child{ world.CreateEntity("child") };
		world.SetParent(child, parent);

		world.DestroyEntity(parent);
		world.DestroyEntity(parent); // 重複
		world.DestroyEntity(child);  // 親の破棄に含まれる(同期点では失効ハンドル)
		world.DestroyEntity(zen::EntityHandle{}); // 無効ハンドルは積まれもしない
		world.FlushPendingDestroys();

		// 子が先・親が後で 1 回ずつ。重複/包含された要求は no-op。
		ASSERT_EQ(observer.events.size(), 2u);
		EXPECT_EQ(observer.events[0], "destroy:child");
		EXPECT_EQ(observer.events[1], "destroy:parent");

		world.FlushPendingDestroys(); // 空の flush は何もしない
		EXPECT_EQ(observer.events.size(), 2u);

		world.RemoveObserver(observer);
	}

	TEST(DeferredDestroyTest, ComponentStaysAttachedUntilFlush)
	{
		zen::World world{};
		RecordingObserver observer{};
		world.AddObserver(observer);

		const zen::EntityHandle id{ world.CreateEntity("e") };
		auto* transform{ new zen::TransformComponent() };
		world.GetEntity(id)->AddComponent(transform);

		world.GetEntity(id)->DestroyComponent(transform->GetComponentHandle());

		// 同期点までは付いたまま(検索に出る・ポインタ有効・通知なし)。
		EXPECT_EQ(world.GetEntity(id)->FindComponentByType<zen::TransformComponent>(), transform);
		EXPECT_TRUE(observer.events.empty());

		world.FlushPendingDestroys();

		EXPECT_EQ(world.GetEntity(id)->FindComponentByType<zen::TransformComponent>(), nullptr);
		ASSERT_EQ(observer.events.size(), 1u);
		EXPECT_EQ(observer.events[0], "remove:e");

		world.RemoveObserver(observer);
	}

	TEST(DeferredDestroyTest, ComponentRequestOnDestroyedEntityIsNoOp)
	{
		zen::World world{};
		RecordingObserver observer{};
		world.AddObserver(observer);

		const zen::EntityHandle id{ world.CreateEntity("e") };
		auto* transform{ new zen::TransformComponent() };
		world.GetEntity(id)->AddComponent(transform);

		// 要求順に実行される: entity が先に消えるので、後続の component 要求は失効ハンドルで no-op。
		world.DestroyEntity(id);
		world.GetEntity(id)->DestroyComponent(transform->GetComponentHandle());
		world.FlushPendingDestroys();

		ASSERT_EQ(observer.events.size(), 1u);
		EXPECT_EQ(observer.events[0], "destroy:e"); // entity 破棄時は component 単位の通知は飛ばない(既存契約)

		world.RemoveObserver(observer);
	}

	TEST(DeferredDestroyTest, DestroyDuringIterationDoesNotBreakTraversal)
	{
		// 導入の動機: 走査の途中で破棄を要求しても、コンテナも手元のポインタも壊れない。
		zen::World world{};
		std::vector<zen::EntityHandle> ids{};
		for (int i{ 0 }; i < 8; ++i)
		{
			ids.push_back(world.CreateEntity("e" + std::to_string(i)));
		}

		size_t visited{ 0 };
		for (const zen::EntityHandle root : world.Roots()) // Roots() を直接走査(コピーしない)
		{
			zen::Entity* entity{ world.GetEntity(root) };
			ASSERT_NE(entity, nullptr);
			world.DestroyEntity(root);                 // 走査中に自分を破棄要求
			EXPECT_FALSE(entity->GetName().empty());   // 要求後もポインタは有効
			++visited;
		}
		EXPECT_EQ(visited, ids.size());

		world.FlushPendingDestroys();
		EXPECT_TRUE(world.Roots().empty());
	}

	TEST(DeferredDestroyTest, RequestsMadeDuringFlushAreProcessedInSameFlush)
	{
		zen::World world{};
		const zen::EntityHandle first{ world.CreateEntity("first") };
		const zen::EntityHandle second{ world.CreateEntity("second") };

		ChainingObserver observer{};
		observer.world = &world;
		observer.next = second;
		world.AddObserver(observer);

		world.DestroyEntity(first);
		world.FlushPendingDestroys(); // first の通知の中で second が要求され、同じ flush で処理される

		ASSERT_EQ(observer.events.size(), 2u);
		EXPECT_EQ(observer.events[0], "destroy:first");
		EXPECT_EQ(observer.events[1], "destroy:second");
		EXPECT_EQ(world.GetEntity(second), nullptr);
		EXPECT_FALSE(world.HasPendingDestroys());

		world.RemoveObserver(observer);
	}

	TEST(DeferredDestroyTest, ImmediateApisDestroyOnTheSpot)
	{
		zen::World world{};
		RecordingObserver observer{};
		world.AddObserver(observer);

		const zen::EntityHandle id{ world.CreateEntity("e") };
		auto* transform{ new zen::TransformComponent() };
		world.GetEntity(id)->AddComponent(transform);

		world.GetEntity(id)->DestroyComponentImmediate(transform->GetComponentHandle());
		EXPECT_EQ(world.GetEntity(id)->FindComponentByType<zen::TransformComponent>(), nullptr);

		world.DestroyEntityImmediate(id);
		EXPECT_EQ(world.GetEntity(id), nullptr);
		EXPECT_FALSE(world.HasPendingDestroys());

		ASSERT_EQ(observer.events.size(), 2u);
		EXPECT_EQ(observer.events[0], "remove:e");
		EXPECT_EQ(observer.events[1], "destroy:e");

		world.RemoveObserver(observer);
	}
}
