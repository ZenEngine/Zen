#include <ZnEngine/Entity/WorldObserver.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityComponent.h>
#include <gtest/gtest.h>

#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>

#include <string>
#include <vector>

// WorldObserver(構造変更通知)の検証。SceneSync を経ない直接 API(DestroyEntity/DestroyComponent)でも
// 必ず発火する=描画 binding / スクリプトインスタンスの自動後始末の土台。
namespace
{
	struct RecordingObserver final : zen::WorldObserver
	{
		std::vector<std::string> events;

		void OnEntityDestroyed(zen::EntityHandle, zen::Entity& entity) override
		{
			events.push_back("destroy:" + entity.GetName());
		}
		void OnComponentAdded(zen::EntityHandle, zen::Entity& entity, zen::EntityComponent&) override
		{
			events.push_back("add:" + entity.GetName());
		}
		void OnComponentRemoving(zen::EntityHandle, zen::Entity& entity, zen::EntityComponent&) override
		{
			events.push_back("remove:" + entity.GetName());
		}
	};

	TEST(WorldObserverTest, NotifiesComponentEventsAndDestroyChildrenFirst)
	{
		zen::World world{};
		RecordingObserver observer{};
		world.AddObserver(observer);

		const zen::EntityHandle parent{ world.CreateEntity("parent") };
		const zen::EntityHandle child{ world.CreateEntity("child") };
		world.SetParent(child, parent);

		auto* component{ new zen::TransformComponent() };
		world.GetEntity(parent)->AddComponent(component);
		world.GetEntity(parent)->DestroyComponent(component->GetComponentHandle());
		world.FlushPendingDestroys(); // 同期点(破棄は遅延。テストは World の所有者として明示する)

		// 子孫ごと破棄: 子が先・親が後の順で通知される(component 単位の remove は entity 破棄に含意)。
		world.DestroyEntity(parent);
		world.FlushPendingDestroys(); // 同期点(破棄は遅延。テストは World の所有者として明示する)

		const std::vector<std::string> expected{ "add:parent", "remove:parent", "destroy:child", "destroy:parent" };
		EXPECT_EQ(observer.events, expected);

		world.RemoveObserver(observer); // World より先に解除する契約(dtor の残存 check)
	}

	TEST(WorldObserverTest, RemovedObserverIsSilent)
	{
		zen::World world{};
		RecordingObserver observer{};
		world.AddObserver(observer);
		world.RemoveObserver(observer);

		const zen::EntityHandle id{ world.CreateEntity("quiet") };
		world.GetEntity(id)->AddComponent(new zen::TransformComponent());
		world.DestroyEntity(id);
		world.FlushPendingDestroys(); // 同期点(破棄は遅延。テストは World の所有者として明示する)
		EXPECT_TRUE(observer.events.empty());
	}

	TEST(WorldObserverTest, StandaloneEntityDoesNotNotify)
	{
		// World 未所属(単体構築)のエンティティは通知経路を持たない(null world で安全)。
		zen::Entity entity{};
		auto* component{ new zen::TransformComponent() };
		entity.AddComponent(component);
		entity.DestroyComponent(component->GetComponentHandle());
	}
}
