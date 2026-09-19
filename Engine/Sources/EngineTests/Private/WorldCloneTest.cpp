#include <ZnEngine/Entity/EntityHandle.h>
#include <cstdint>
#include <gtest/gtest.h>

#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldClone.h>
#include <vector>

namespace zen::test
{
	// CloneWorld: エンティティ階層 + コンポーネント値を深いコピーし、src と独立であることを検証する。
	TEST(WorldCloneTest, ClonesEntitiesComponentsAndHierarchy)
	{
		World src{};

		const EntityHandle parent{ src.CreateEntity("parent") };
		{
			auto* transform{ new TransformComponent() };
			src.GetEntity(parent)->AddComponent(transform);
			transform->SetLocalTransform(
				Vector3f{ 1.0f, 2.0f, 3.0f }, Quaternion{}, Vector3f{ 2.0f, 2.0f, 2.0f });
		}

		const EntityHandle child{ src.CreateEntity("child") };
		(void)src.SetParent(child, parent);
		{
			auto* transform{ new TransformComponent() };
			src.GetEntity(child)->AddComponent(transform);
			transform->SetLocalTransform(
				Vector3f{ 4.0f, 5.0f, 6.0f }, Quaternion{}, Vector3f{ 1.0f, 1.0f, 1.0f });
		}

		World dst{};
		const std::vector<EntityHandleRemap> remap{ CloneWorld(src, dst) };

		// 対応表: 生成した 2 エンティティ分。src は必ず dst と別 id(別 slot_map)= 二世界の写像に使う。
		ASSERT_EQ(remap.size(), 2u);
		for (const EntityHandleRemap& pair : remap)
		{
			EXPECT_NE(static_cast<uint64_t>(pair.src), 0u);
			EXPECT_NE(static_cast<uint64_t>(pair.dst), 0u);
			EXPECT_EQ(dst.GetEntity(pair.dst)->GetName(), src.GetEntity(pair.src)->GetName());
		}

		// 階層: ルート 1 個(parent)、子 1 個(child)。
		ASSERT_EQ(dst.Roots().size(), 1u);
		Entity* dstParent{ dst.GetEntity(dst.Roots().front()) };
		ASSERT_NE(dstParent, nullptr);
		EXPECT_EQ(dstParent->GetName(), "parent");
		ASSERT_EQ(dstParent->GetChildren().size(), 1u);

		// 値: parent の transform が一致。
		TransformComponent* dstParentTransform{ dstParent->FindComponentByType<TransformComponent>() };
		ASSERT_NE(dstParentTransform, nullptr);
		EXPECT_FLOAT_EQ(dstParentTransform->GetLocalTranslation().GetX(), 1.0f);
		EXPECT_FLOAT_EQ(dstParentTransform->GetLocalTranslation().GetY(), 2.0f);
		EXPECT_FLOAT_EQ(dstParentTransform->GetLocalTranslation().GetZ(), 3.0f);
		EXPECT_FLOAT_EQ(dstParentTransform->GetLocalScale().GetX(), 2.0f);

		// 子: 名前 + transform が一致。
		Entity* dstChild{ dst.GetEntity(dstParent->GetChildren().front()) };
		ASSERT_NE(dstChild, nullptr);
		EXPECT_EQ(dstChild->GetName(), "child");
		TransformComponent* dstChildTransform{ dstChild->FindComponentByType<TransformComponent>() };
		ASSERT_NE(dstChildTransform, nullptr);
		EXPECT_FLOAT_EQ(dstChildTransform->GetLocalTranslation().GetX(), 4.0f);
		EXPECT_FLOAT_EQ(dstChildTransform->GetLocalTranslation().GetZ(), 6.0f);

		// 独立性(深いコピー): src を変えても dst は不変。
		src.GetEntity(parent)->FindComponentByType<TransformComponent>()->SetLocalTransform(
			Vector3f{ 99.0f, 0.0f, 0.0f }, Quaternion{}, Vector3f{ 1.0f, 1.0f, 1.0f });
		EXPECT_FLOAT_EQ(dstParentTransform->GetLocalTranslation().GetX(), 1.0f);
	}
}
