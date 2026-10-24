#include <ZnCore/Strings/String.h>
#include <ZnCore/Containers/Span.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnEngine/Assets/ResPrefab.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/PointLightComponent.h>
#include <ZnEngine/Components/ScriptComponent.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/PrefabInstantiator.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldObserver.h>
#include <ZnCore/Reflection/Cast.h>
#include <ZnFileSystem/Archive.h>
#include <ZnFileSystem/TaggedSerialization.h>
#include <cstdint>
#include <cstddef>
#include <gtest/gtest.h>
#include <memory>
#include <vector>

// SpawnPrefab(cooked 'ZPFB' → World 実体化)を検証する: 親子順・コンポーネント値(タグ付きブロブ)・
// ルート TRS 適用・NotifyEntityReady の発火。cooked はテスト内で cook host と同一レイアウトを書く。
using namespace zen;

namespace
{
	constexpr uint32_t kCookedMagic{ 0x5A504642u }; // 'ZPFB'(PrefabInstantiator.cpp と一致)
	constexpr uint32_t kCookedVersion{ 4 }; // v4: コンポーネント record に componentLocalId(型名の直後)
	uint64_t noComponentId{ 0 }; // 参照されないコンポーネント(BinaryWriter は左辺値で受けるので非 const)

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
			writer(transformType, noComponentId);
			TransformComponent transform{};
			SaveTagged(writer, transform);
			String lightType{ u8"PointLightComponent" };
			writer(lightType, noComponentId);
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
			writer(transformType, noComponentId);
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
		void OnEntityReady(EntityHandle, Entity&) override { ++count; }
		int count{ 0 };
	};

	/** root("scripted": Transform + スクリプト "Game.Probe" blob={1,2,3})の cooked(v3 のスクリプト record)。 */
	[[nodiscard]] std::vector<std::byte> BuildCookedPrefabWithScript()
	{
		BinaryWriter writer{ kCookedVersion };
		uint32_t magic{ kCookedMagic };
		uint32_t version{ kCookedVersion };
		uint32_t dependencyCount{ 0 };
		uint32_t entityCount{ 1 };
		writer(magic, version, dependencyCount, entityCount);
		uint64_t localId{ 1 };
		uint64_t parentLocalId{ 0 };
		int32_t index{ 0 };
		String name{ u8"scripted" };
		uint8_t visible{ 1 };
		uint32_t componentCount{ 2 };
		writer(localId, parentLocalId, index, name, visible, componentCount);
		// スクリプト record を先に置く(実体化側は native 部が揃ってから結線する=順序に依存しない)。
		String anchorType{ u8"ScriptComponent" };
		String scriptType{ u8"Game.Probe" };
		std::vector<uint8_t> fields{ 1, 2, 3 };
		writer(anchorType, noComponentId, scriptType, fields);
		String transformType{ u8"TransformComponent" };
		writer(transformType, noComponentId);
		TransformComponent transform{};
		transform.SetLocalTransform(Vector3f{ 7.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		SaveTagged(writer, transform);
		const Span<const std::byte> data{ writer.GetData() };
		return std::vector<std::byte>{ data.begin(), data.end() };
	}

	/** managed 側の代役: 結線口(ScriptComponentSink)への通知を記録する。 */
	class RecordingSink final : public ScriptComponentSink
	{
	public:
		struct Attached final
		{
			EntityHandle entity{};
			String type{};
			std::vector<std::byte> fields{};
			bool transformWasPresent{ false }; // 通知時点で native 部(Transform)が揃っていたか
			bool insideBatch{ false };         // 取り付けのバッチの中で届いたか(ライフサイクルが値の後になる)
		};

		explicit RecordingSink(World& world) : ScriptComponentSink{ world }, _world{ world } {}

		[[nodiscard]] bool IsScriptType(StringView) const override { return true; }

		// 組み立て経路は直接 attach を使わない(値はアンカーが運び、World の通知で届く)。
		void OnScriptAttached(EntityHandle, StringView, Span<const std::byte>, ComponentHandle) override { ++directAttached; }
		void OnScriptDetached(EntityHandle, StringView, ComponentHandle) override {}

		// managed へ届く 2 つの通知(ScriptHost の DeliverScript と同じ受け口)。
		void OnComponentAdded(EntityHandle entity, Entity&, EntityComponent& component) override
		{
			if (const ScriptComponent* anchor{ Cast<ScriptComponent>(&component) })
			{
				Record(entity, *anchor);
			}
		}
		void OnScriptValuesChanged(EntityHandle entity, Entity&, ScriptComponent& anchor) override { Record(entity, anchor); }
		void OnAttachBatchBegin() override { ++batchDepth; }
		void OnAttachBatchEnd() override { --batchDepth; }

		void Record(const EntityHandle entity, const ScriptComponent& anchor)
		{
			Entity* const owner{ _world.GetEntity(entity) };
			const Span<const std::byte> fields{ anchor.GetFields() };
			attached.push_back(Attached{ entity, String{ StringView{ anchor.GetScriptType().c_str() } },
				std::vector<std::byte>{ fields.begin(), fields.end() },
				owner != nullptr && owner->FindComponentByType<TransformComponent>() != nullptr, batchDepth > 0 });
		}

		std::vector<Attached> attached{};
		int directAttached{ 0 };
		int batchDepth{ 0 };

	private:
		World& _world;
	};
}

TEST(PrefabSpawnTest, ScriptRecordAddsAnchorAndNotifiesSinkAfterNativeComponents)
{
	World world{};
	auto* const sink{ new RecordingSink{ world } };
	world.Subsystems().RegisterInstance<ScriptComponentSink>(std::unique_ptr<ScriptComponentSink>{ sink });
	ASSERT_TRUE(world.Subsystems().Initialize());
	world.AddObserver(*sink); // 実物(ScriptHost の sink)と同じく World を購読する

	ResourceManager resources{};
	ResPrefab prefab{};
	const std::vector<std::byte> cooked{ BuildCookedPrefabWithScript() };
	prefab.SetCookedEntities(Span<const std::byte>{ cooked.data(), cooked.size() });

	const PrefabSpawnResult result{ SpawnLevel(world, resources, prefab) };
	ASSERT_EQ(result.entities.size(), 1u);
	Entity* const entity{ world.GetEntity(result.root) };
	ASSERT_NE(entity, nullptr);

	// アンカー(ScriptComponent)が付き、型名が入っている。native 部(Transform)も通常どおり読めている。
	ScriptComponent* const anchor{ entity->FindComponentByType<ScriptComponent>() };
	ASSERT_NE(anchor, nullptr);
	EXPECT_EQ(anchor->GetScriptType(), u8"Game.Probe");
	ASSERT_NE(entity->FindComponentByType<TransformComponent>(), nullptr);
	EXPECT_FLOAT_EQ(entity->FindComponentByType<TransformComponent>()->GetLocalTranslation().GetX(), 7.0f);

	// 値はアンカーが持つ。
	EXPECT_EQ((std::vector<std::byte>{ anchor->GetFields().begin(), anchor->GetFields().end() }),
		(std::vector<std::byte>{ std::byte{ 1 }, std::byte{ 2 }, std::byte{ 3 } }));

	// 購読者へは ① アンカーの追加(値はまだ空 = 全個体を先に作る)→ ② 値の置き換え(参照を引いた後)の順で届き、
	// どちらも取り付けのバッチの中(ライフサイクルは値の後)。② の時点で native 部が揃っている(record の並び順に依存しない)。
	ASSERT_EQ(sink->attached.size(), 2u);
	EXPECT_TRUE(sink->attached[0].fields.empty());
	EXPECT_TRUE(sink->attached[0].insideBatch);
	EXPECT_EQ(sink->attached[1].entity, result.root);
	EXPECT_EQ(sink->attached[1].type.ToView(), StringView{ u8"Game.Probe" });
	EXPECT_EQ(sink->attached[1].fields, (std::vector<std::byte>{ std::byte{ 1 }, std::byte{ 2 }, std::byte{ 3 } }));
	EXPECT_TRUE(sink->attached[1].transformWasPresent);
	EXPECT_TRUE(sink->attached[1].insideBatch);
	EXPECT_EQ(sink->batchDepth, 0);
	EXPECT_EQ(sink->directAttached, 0); // 組み立て経路は直接 attach を使わない

	world.RemoveObserver(*sink);
	world.Subsystems().Deinitialize();
}

TEST(PrefabSpawnTest, ScriptRecordWithoutSinkKeepsAnchor)
{
	// スクリプト無し運転(sink 未登録)でも cooked は読め、アンカーだけ残る(レベルの事実は保たれる)。
	World world{};
	ResourceManager resources{};
	ResPrefab prefab{};
	const std::vector<std::byte> cooked{ BuildCookedPrefabWithScript() };
	prefab.SetCookedEntities(Span<const std::byte>{ cooked.data(), cooked.size() });

	const PrefabSpawnResult result{ SpawnLevel(world, resources, prefab) };
	ASSERT_EQ(result.entities.size(), 1u);
	Entity* const entity{ world.GetEntity(result.root) };
	ASSERT_NE(entity, nullptr);
	ASSERT_NE(entity->FindComponentByType<ScriptComponent>(), nullptr);
	EXPECT_EQ(entity->FindComponentByType<ScriptComponent>()->GetScriptType(), u8"Game.Probe");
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
	const PrefabSpawnResult result{ SpawnPrefab(world, resources, prefab, EntityHandle{}, transform) };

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

	const PrefabSpawnResult result{ SpawnPrefab(world, resources, prefab, EntityHandle{}, WorldTransform{}) };
	EXPECT_TRUE(result.entities.empty());
	EXPECT_TRUE(world.Roots().empty());
}
