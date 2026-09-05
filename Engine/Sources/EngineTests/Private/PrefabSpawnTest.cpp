#include <ZnCore/Strings/String.h>
#include <ZnCore/Containers/Span.h>
#include <ZnEngine/Entity/EntityId.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnEngine/Assets/ResPrefab.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/PointLightComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/PrefabInstantiator.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldObserver.h>
#include <ZnFileSystem/Archive.h>
#include <ZnFileSystem/TaggedSerialization.h>
#include <cstdint>
#include <cstddef>
#include <gtest/gtest.h>
#include <vector>

// SpawnPrefab(cooked 'ZPFB' → World 実体化)を検証する: 親子順・コンポーネント値(タグ付きブロブ)・
// ルート TRS 適用・NotifyEntityReady の発火。cooked はテスト内で cook host と同一レイアウトを書く。
using namespace zen;

namespace
{
	constexpr uint32_t kCookedMagic{ 0x5A504642u }; // 'ZPFB'(PrefabInstantiator.cpp と一致)
	constexpr uint32_t kCookedVersion{ 2 }; // v2: entity record に visible(uint8)

	/** root("spawned-root": Transform+PointLight(intensity=42))+子("spawned-child": Transform)の cooked。 */
	[[nodiscard]] std::vector<std::byte> BuildCookedPrefab()
	{
		BinaryWriter writer{ kCookedVersion };
		uint32_t magic{ kCookedMagic };
		uint32_t version{ kCookedVersion };
		uint32_t dependencyCount{ 0 };
		uint32_t entityCount{ 2 };
		writer(magic, version, dependencyCount, entityCount);

		// root(localId=1)
		{
			uint64_t localId{ 1 };
			uint64_t parentLocalId{ 0 };
			int32_t index{ 0 };
			String name{ u8"spawned-root" };
			uint8_t visible{ 1 };
			uint32_t componentCount{ 2 };
			writer(localId, parentLocalId, index, name, visible, componentCount);
			String transformType{ u8"TransformComponent" };
			writer(transformType);
			TransformComponent transform{};
			SaveTagged(writer, transform);
			String lightType{ u8"PointLightComponent" };
			writer(lightType);
			PointLightComponent light{};
			light.SetIntensity(42.0f);
			SaveTagged(writer, light);
		}
		// child(localId=2, parent=1)
		{
			uint64_t localId{ 2 };
			uint64_t parentLocalId{ 1 };
			int32_t index{ 0 };
			String name{ u8"spawned-child" };
			uint8_t visible{ 0 }; // 永続の非表示(cooked に乗り、spawn 後の Entity::IsVisible() が false)
			uint32_t componentCount{ 1 };
			writer(localId, parentLocalId, index, name, visible, componentCount);
			String transformType{ u8"TransformComponent" };
			writer(transformType);
			TransformComponent transform{};
			SaveTagged(writer, transform);
		}

		const Span<const std::byte> data{ writer.GetData() };
		return std::vector<std::byte>{ data.begin(), data.end() };
	}

	/** OnEntityReady の発火を数える観測者(spawn の完成通知契約の検証)。 */
	class ReadyCounter final : public WorldObserver
	{
	public:
		void OnEntityReady(EntityId, Entity&) override { ++count; }
		int count{ 0 };
	};
}

TEST(PrefabSpawnTest, SpawnsHierarchyAppliesValuesAndNotifiesReady)
{
	World world{};
	ResourceManager resources{};
	ResPrefab prefab{};
	const std::vector<std::byte> cooked{ BuildCookedPrefab() };
	prefab.SetCookedEntities(Span<const std::byte>{ cooked.data(), cooked.size() });

	ReadyCounter ready{};
	world.AddObserver(ready);

	WorldTransform transform{};
	transform.translation = Vector3f{ 1.0f, 2.0f, 3.0f };
	const PrefabSpawnResult result{ SpawnPrefab(world, resources, prefab, EntityId{}, transform) };

	ASSERT_EQ(result.entities.size(), 2u);
	EXPECT_EQ(ready.count, 2); // 完成通知は全 entity へ(描画 binding の追従点)

	Entity* root{ world.GetEntity(result.root) };
	ASSERT_NE(root, nullptr);
	EXPECT_EQ(root->GetName(), "spawned-root");
	// ルート TRS が適用され、コンポーネント値(タグ付きブロブ)が入っている。
	EXPECT_FLOAT_EQ(root->FindComponentByType<TransformComponent>()->GetLocalTranslation().GetZ(), 3.0f);
	EXPECT_FLOAT_EQ(root->FindComponentByType<PointLightComponent>()->GetIntensity(), 42.0f);
	// 子はルートの下に付く(cook の親→子順)。
	ASSERT_EQ(root->GetChildren().size(), 1u);
	Entity* child{ world.GetEntity(root->GetChildren()[0]) };
	ASSERT_NE(child, nullptr);
	EXPECT_EQ(child->GetName(), "spawned-child");
	// 永続の可視フラグ(cooked v2)が spawn に反映される: root=表示、child=非表示(階層合成も非表示)。
	EXPECT_TRUE(root->IsVisible());
	EXPECT_TRUE(root->IsVisibleInHierarchy());
	EXPECT_FALSE(child->IsVisible());
	EXPECT_FALSE(child->IsVisibleInHierarchy());

	world.RemoveObserver(ready);
}

TEST(PrefabSpawnTest, RejectsCorruptCookedPayload)
{
	World world{};
	ResourceManager resources{};
	ResPrefab prefab{};
	const std::byte garbage[8]{};
	prefab.SetCookedEntities(Span<const std::byte>{ garbage, sizeof(garbage) });

	const PrefabSpawnResult result{ SpawnPrefab(world, resources, prefab, EntityId{}, WorldTransform{}) };
	EXPECT_TRUE(result.entities.empty());
	EXPECT_TRUE(world.Roots().empty());
}
