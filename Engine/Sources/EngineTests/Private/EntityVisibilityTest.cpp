#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldClone.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <vector>

// Entity 可視性(Docs/Design/EntityVisibility.md §3-1): 導出は World の 1 か所。
//  (a) 親を隠すと子孫の VisibleInHierarchy が false になり、変更リストに積まれる
//  (b) 隠れた親へ SetParent した子は false になる / 脱出で true に戻る
//  (c) 再表示で戻る
//  (d) CloneWorld は EditorHidden を落とし、Visible を保つ
//  (e) 変化なしの呼び出しは変更リストに積まない
namespace zen::test
{
	namespace
	{
		bool Contains(const std::vector<EntityHandle>& list, const EntityHandle id)
		{
			return std::find(list.begin(), list.end(), id) != list.end();
		}

		void DrainChanges(World& world)
		{
			std::vector<EntityHandle> sink{};
			world.TakeChangedEntities(sink);
			world.AdvanceChangeTick();
		}
	}

	TEST(EntityVisibilityTest, DefaultsAreVisible)
	{
		World world{};
		const EntityHandle id{ world.CreateEntity("e") };
		const Entity* entity{ world.GetEntity(id) };
		EXPECT_TRUE(entity->IsVisible());
		EXPECT_FALSE(entity->IsEditorHidden());
		EXPECT_TRUE(entity->IsVisibleInHierarchy());
	}

	TEST(EntityVisibilityTest, HidingParentPropagatesToDescendantsAndMarksChanged)
	{
		World world{};
		const EntityHandle parent{ world.CreateEntity("parent") };
		const EntityHandle child{ world.CreateEntity("child") };
		const EntityHandle grandchild{ world.CreateEntity("grandchild") };
		(void)world.SetParent(child, parent);
		(void)world.SetParent(grandchild, child);
		DrainChanges(world);

		world.SetEditorHidden(parent, true);
		EXPECT_TRUE(world.GetEntity(parent)->IsVisible());          // 永続フラグは不変
		EXPECT_TRUE(world.GetEntity(parent)->IsEditorHidden());
		EXPECT_FALSE(world.GetEntity(parent)->IsVisibleInHierarchy());
		EXPECT_FALSE(world.GetEntity(child)->IsVisibleInHierarchy());
		EXPECT_FALSE(world.GetEntity(grandchild)->IsVisibleInHierarchy());
		EXPECT_FALSE(world.GetEntity(child)->IsEditorHidden());       // 子の入力は触らない
		// 合成値が変わった 3 つ全部が変更リストに載る(描画側の追従点)。
		EXPECT_TRUE(Contains(world.ChangedEntities(), parent));
		EXPECT_TRUE(Contains(world.ChangedEntities(), child));
		EXPECT_TRUE(Contains(world.ChangedEntities(), grandchild));
		DrainChanges(world);

		// (c) 再表示で戻る。
		world.SetEditorHidden(parent, false);
		EXPECT_TRUE(world.GetEntity(parent)->IsVisibleInHierarchy());
		EXPECT_TRUE(world.GetEntity(child)->IsVisibleInHierarchy());
		EXPECT_TRUE(world.GetEntity(grandchild)->IsVisibleInHierarchy());
		EXPECT_TRUE(Contains(world.ChangedEntities(), grandchild));
	}

	TEST(EntityVisibilityTest, ChildHiddenByItselfStaysHiddenWhenParentIsShown)
	{
		World world{};
		const EntityHandle parent{ world.CreateEntity("parent") };
		const EntityHandle child{ world.CreateEntity("child") };
		(void)world.SetParent(child, parent);
		world.SetVisible(child, false);
		world.SetEditorHidden(parent, true);
		world.SetEditorHidden(parent, false);
		EXPECT_TRUE(world.GetEntity(parent)->IsVisibleInHierarchy());
		EXPECT_FALSE(world.GetEntity(child)->IsVisibleInHierarchy()); // 自分の Visible=false が残る
		world.SetVisible(child, true);
		EXPECT_TRUE(world.GetEntity(child)->IsVisibleInHierarchy());
	}

	TEST(EntityVisibilityTest, ReparentingIntoHiddenTreeRecomputes)
	{
		World world{};
		const EntityHandle hidden{ world.CreateEntity("hidden") };
		world.SetEditorHidden(hidden, true);
		const EntityHandle mover{ world.CreateEntity("mover") };
		const EntityHandle moverChild{ world.CreateEntity("moverChild") };
		(void)world.SetParent(moverChild, mover);
		DrainChanges(world);

		(void)world.SetParent(mover, hidden);
		EXPECT_FALSE(world.GetEntity(mover)->IsVisibleInHierarchy());
		EXPECT_FALSE(world.GetEntity(moverChild)->IsVisibleInHierarchy());
		EXPECT_TRUE(Contains(world.ChangedEntities(), moverChild));

		(void)world.SetParent(mover, EntityHandle{}); // ルートへ脱出
		EXPECT_TRUE(world.GetEntity(mover)->IsVisibleInHierarchy());
		EXPECT_TRUE(world.GetEntity(moverChild)->IsVisibleInHierarchy());
	}

	TEST(EntityVisibilityTest, NoOpCallsDoNotMarkChanged)
	{
		World world{};
		const EntityHandle id{ world.CreateEntity("e") };
		DrainChanges(world);
		world.SetVisible(id, true);        // 既に true
		world.SetEditorHidden(id, false);  // 既に false
		EXPECT_TRUE(world.ChangedEntities().empty());
		world.SetVisible(EntityHandle{}, false); // 無効 id は no-op
		EXPECT_TRUE(world.ChangedEntities().empty());
	}

	TEST(EntityVisibilityTest, CloneKeepsVisibleAndDropsEditorHidden)
	{
		World src{};
		const EntityHandle persistent{ src.CreateEntity("persistent") };
		src.SetVisible(persistent, false);
		const EntityHandle temporary{ src.CreateEntity("temporary") };
		src.SetEditorHidden(temporary, true);
		const EntityHandle child{ src.CreateEntity("child") };
		(void)src.SetParent(child, temporary);

		World dst{};
		const std::vector<EntityHandleRemap> remap{ CloneWorld(src, dst) };
		ASSERT_EQ(remap.size(), 3u);
		const auto find = [&](const EntityHandle srcId)
		{
			for (const EntityHandleRemap& entry : remap)
			{
				if (entry.src == srcId) { return dst.GetEntity(entry.dst); }
			}
			return static_cast<Entity*>(nullptr);
		};
		// 永続の Visible は複製される(PIE でも消える)。
		EXPECT_FALSE(find(persistent)->IsVisible());
		EXPECT_FALSE(find(persistent)->IsVisibleInHierarchy());
		// エディタの一時非表示は複製されない(PIE では見える)。子も同様。
		EXPECT_FALSE(find(temporary)->IsEditorHidden());
		EXPECT_TRUE(find(temporary)->IsVisibleInHierarchy());
		EXPECT_TRUE(find(child)->IsVisibleInHierarchy());
	}
}
