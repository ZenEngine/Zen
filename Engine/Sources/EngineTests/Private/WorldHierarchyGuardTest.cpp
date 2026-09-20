#include <ZnEngine/Entity/EntityHandle.h>
#include <gtest/gtest.h>

#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/World.h>

// SetParent の循環ガード検証。階層は常にツリー(循環を許すと DestroyEntity と
// 描画同期のサブツリー再帰が無限再帰する)。
namespace
{
	TEST(WorldHierarchyGuardTest, RejectsReparentToSelfAndDescendants)
	{
		zen::World world{};
		const zen::EntityHandle a{ world.CreateEntity("a") };
		const zen::EntityHandle b{ world.CreateEntity("b") };
		const zen::EntityHandle c{ world.CreateEntity("c") };
		EXPECT_TRUE(world.SetParent(b, a));
		EXPECT_TRUE(world.SetParent(c, b)); // a → b → c

		EXPECT_FALSE(world.SetParent(a, a)); // 自分自身
		EXPECT_FALSE(world.SetParent(a, b)); // 直接の子
		EXPECT_FALSE(world.SetParent(a, c)); // 孫

		// 拒否後も階層は無傷(a はルートのまま、チェーンは a→b→c)。
		EXPECT_EQ(world.GetEntity(a)->GetParent(), zen::EntityHandle{});
		EXPECT_EQ(world.GetEntity(b)->GetParent(), a);
		EXPECT_EQ(world.GetEntity(c)->GetParent(), b);

		// ツリー不変条件が守られている=子孫ごと破棄が停止する(循環していればここで無限再帰)。
		world.DestroyEntity(a);
		world.FlushPendingDestroys(); // 同期点(破棄は遅延。テストは World の所有者として明示する)
		EXPECT_EQ(world.GetEntity(a), nullptr);
		EXPECT_EQ(world.GetEntity(c), nullptr);
	}

	TEST(WorldHierarchyGuardTest, ValidReparentStillWorks)
	{
		zen::World world{};
		const zen::EntityHandle a{ world.CreateEntity("a") };
		const zen::EntityHandle b{ world.CreateEntity("b") };
		const zen::EntityHandle c{ world.CreateEntity("c") };
		EXPECT_TRUE(world.SetParent(b, a));
		EXPECT_TRUE(world.SetParent(c, b));

		EXPECT_TRUE(world.SetParent(c, a));           // 兄弟位置へ(有効な付け替え)
		EXPECT_EQ(world.GetEntity(c)->GetParent(), a);
		EXPECT_TRUE(world.SetParent(b, zen::EntityHandle{})); // ルートへ戻す
		EXPECT_EQ(world.GetEntity(b)->GetParent(), zen::EntityHandle{});
	}
}
