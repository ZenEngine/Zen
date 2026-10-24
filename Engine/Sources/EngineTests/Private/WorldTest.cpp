#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Components/LightComponent.h>
#include <ZnCore/Reflection/Cast.h>

#include <gtest/gtest.h>

namespace
{
	// エンティティ階層(親子)+ 名前。Unity 流: Entity が階層、transform 親子はここで表す。
	TEST(WorldTest, NameAndEntityHierarchy)
	{
		zen::World world{};
		const zen::EntityHandle parent{ world.CreateEntity("Parent") };
		const zen::EntityHandle child{ world.CreateEntity("Child") };
		world.SetParent(child, parent);

		ASSERT_NE(world.GetEntity(parent), nullptr);
		ASSERT_NE(world.GetEntity(child), nullptr);
		EXPECT_EQ(world.GetEntity(parent)->GetName(), "Parent");
		EXPECT_EQ(world.GetEntity(child)->GetName(), "Child");

		EXPECT_TRUE(world.GetEntity(child)->GetParent() == parent);
		ASSERT_EQ(world.GetEntity(parent)->GetChildren().size(), 1u);
		EXPECT_TRUE(world.GetEntity(parent)->GetChildren()[0] == child);
		ASSERT_EQ(world.Roots().size(), 1u);
		EXPECT_TRUE(world.Roots()[0] == parent);

		// ルートを消すと子孫ごと消える。
		world.DestroyEntity(parent);
		world.FlushPendingDestroys(); // 同期点(破棄は遅延。テストは World の所有者として明示する)
		EXPECT_EQ(world.GetEntity(parent), nullptr);
		EXPECT_EQ(world.GetEntity(child), nullptr);
		EXPECT_TRUE(world.Roots().empty());
	}

	// 付け替え: child を別の親へ移すと、旧親の子リストから外れ新親へ付く。
	TEST(WorldTest, Reparent)
	{
		zen::World world{};
		const zen::EntityHandle a{ world.CreateEntity("A") };
		const zen::EntityHandle b{ world.CreateEntity("B") };
		const zen::EntityHandle c{ world.CreateEntity("C") };
		world.SetParent(c, a);
		ASSERT_EQ(world.GetEntity(a)->GetChildren().size(), 1u);

		world.SetParent(c, b); // a → b へ付け替え
		EXPECT_TRUE(world.GetEntity(c)->GetParent() == b);
		EXPECT_TRUE(world.GetEntity(a)->GetChildren().empty());
		ASSERT_EQ(world.GetEntity(b)->GetChildren().size(), 1u);
		EXPECT_TRUE(world.GetEntity(b)->GetChildren()[0] == c);
	}

	// コンポーネントはフラット: 1 エンティティに LightComponent を複数、階層なしで持てる。
	TEST(WorldTest, FlatLightComponents)
	{
		zen::World world{};
		const zen::EntityHandle id{ world.CreateEntity("Light") };
		zen::Entity* entity{ world.GetEntity(id) };
		ASSERT_NE(entity, nullptr);

		entity->AddComponent(new zen::LightComponent());
		entity->AddComponent(new zen::LightComponent());

		int lightCount{ 0 };
		entity->ForEachComponent([&](zen::EntityComponent& component)
		{
			if (zen::LightComponent* light{ zen::Cast<zen::LightComponent>(&component) })
			{
				EXPECT_EQ(light->GetLightKind(), zen::LightKind::Directional);
				++lightCount;
			}
		});
		EXPECT_EQ(lightCount, 2); // フラットに 2 つ共存
	}
}
