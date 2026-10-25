#include <ZnEngine/Entity/ChangeSink.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldClone.h>
#include <gtest/gtest.h>

#include <vector>

// Entity 可視性(Docs/Design/EntityVisibility.md §3-1): 導出は World の 1 か所。
//  (a) 親を隠すと子孫の VisibleInHierarchy が false になり、変更として積まれる(購読者の表へ)
//  (b) 隠れた親へ SetParent した子は false になる / 脱出で true に戻る
//  (c) 再表示で戻る
//  (d) CloneWorld は EditorHidden を落とし、Visible を保つ
//  (e) 変化なしの呼び出しは変更を積まない
namespace zen::test
{
	namespace
	{
		/** 変更の購読者(描画の binder の代わり)。引き取った記録を溜め、entity が含まれるかを答える。World より後に宣言する(先に解除)。 */
		struct ChangeProbe final : ChangeSink
		{
			explicit ChangeProbe(World& world) : _world{ world } { _world.SubscribeChanges(*this); }
			~ChangeProbe() override { _world.UnsubscribeChanges(*this); }

			[[nodiscard]] bool Contains(const EntityHandle id)
			{
				std::vector<EntityChangeRecord> taken{};
				_world.TakeChanges(*this, taken);
				_records.insert(_records.end(), taken.begin(), taken.end());
				for (const EntityChangeRecord& record : _records)
				{
					if (record.entity == id)
					{
						return true;
					}
				}
				return false;
			}

			/** 溜めた記録と未消費の表を空にする(flush 相当)。 */
			void Drain()
			{
				std::vector<EntityChangeRecord> taken{};
				_world.TakeChanges(*this, taken);
				_records.clear();
				_world.AdvanceChangeTick();
			}

			[[nodiscard]] bool Empty() const noexcept { return _records.empty() && _world.PendingChangeCount(*this) == 0; }

		private:
			World& _world;
			std::vector<EntityChangeRecord> _records{};
		};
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
		ChangeProbe changes{ world };
		const EntityHandle parent{ world.CreateEntity("parent") };
		const EntityHandle child{ world.CreateEntity("child") };
		const EntityHandle grandchild{ world.CreateEntity("grandchild") };
		(void)world.SetParent(child, parent);
		(void)world.SetParent(grandchild, child);
		changes.Drain();

		world.SetEditorHidden(parent, true);
		EXPECT_TRUE(world.GetEntity(parent)->IsVisible());          // 永続フラグは不変
		EXPECT_TRUE(world.GetEntity(parent)->IsEditorHidden());
		EXPECT_FALSE(world.GetEntity(parent)->IsVisibleInHierarchy());
		EXPECT_FALSE(world.GetEntity(child)->IsVisibleInHierarchy());
		EXPECT_FALSE(world.GetEntity(grandchild)->IsVisibleInHierarchy());
		EXPECT_FALSE(world.GetEntity(child)->IsEditorHidden());       // 子の入力は触らない
		// 合成値が変わった 3 つ全部が変更として積まれる(描画側の追従点)。
		EXPECT_TRUE(changes.Contains(parent));
		EXPECT_TRUE(changes.Contains(child));
		EXPECT_TRUE(changes.Contains(grandchild));
		changes.Drain();

		// (c) 再表示で戻る。
		world.SetEditorHidden(parent, false);
		EXPECT_TRUE(world.GetEntity(parent)->IsVisibleInHierarchy());
		EXPECT_TRUE(world.GetEntity(child)->IsVisibleInHierarchy());
		EXPECT_TRUE(world.GetEntity(grandchild)->IsVisibleInHierarchy());
		EXPECT_TRUE(changes.Contains(grandchild));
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
		ChangeProbe changes{ world };
		const EntityHandle hidden{ world.CreateEntity("hidden") };
		world.SetEditorHidden(hidden, true);
		const EntityHandle mover{ world.CreateEntity("mover") };
		const EntityHandle moverChild{ world.CreateEntity("moverChild") };
		(void)world.SetParent(moverChild, mover);
		changes.Drain();

		(void)world.SetParent(mover, hidden);
		EXPECT_FALSE(world.GetEntity(mover)->IsVisibleInHierarchy());
		EXPECT_FALSE(world.GetEntity(moverChild)->IsVisibleInHierarchy());
		EXPECT_TRUE(changes.Contains(moverChild));

		(void)world.SetParent(mover, EntityHandle{}); // ルートへ脱出
		EXPECT_TRUE(world.GetEntity(mover)->IsVisibleInHierarchy());
		EXPECT_TRUE(world.GetEntity(moverChild)->IsVisibleInHierarchy());
	}

	TEST(EntityVisibilityTest, NoOpCallsDoNotMarkChanged)
	{
		World world{};
		ChangeProbe changes{ world };
		const EntityHandle id{ world.CreateEntity("e") };
		changes.Drain();
		world.SetVisible(id, true);        // 既に true
		world.SetEditorHidden(id, false);  // 既に false
		EXPECT_TRUE(changes.Empty());
		world.SetVisible(EntityHandle{}, false); // 無効 id は no-op
		EXPECT_TRUE(changes.Empty());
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
