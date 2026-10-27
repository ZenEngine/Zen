#include <ZnEngine/Entity/ComponentValues.h> // WriteComponentValues(cooked の値 = ZTFS v2)
#include <ZnCore/Strings/String.h>
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/ProductBlob.h>
#include <ZnEngine/Assets/Products/PrefabProduct.h>
#include <ZnEngine/Engine.products.generated.h> // ProductTraits<PrefabProduct>
#include <ZnEngine/Components/CharacterControllerComponent.h>
#include <ZnEngine/Components/PlayerInputComponent.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZenTesting/RepositoryPaths.h>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string_view>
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
	constexpr uint32_t kCookedMagic{ kCookedEntitiesMagic }; // 'ZPFB'(PrefabInstantiator.h)
	constexpr uint32_t kCookedVersion{ kCookedEntitiesVersion }; // v5: 値は ZTFS v2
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
			{ std::vector<std::byte> cookedFields{ WriteComponentValues(transform) }; writer(cookedFields); }
			String lightType{ u8"PointLightComponent" };
			writer(lightType, noComponentId);
			PointLightComponent light{};
			light.SetIntensity(42.0f);
			{ std::vector<std::byte> cookedFields{ WriteComponentValues(light) }; writer(cookedFields); }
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
			{ std::vector<std::byte> cookedFields{ WriteComponentValues(transform) }; writer(cookedFields); }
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
		{ std::vector<std::byte> cookedFields{ WriteComponentValues(transform) }; writer(cookedFields); }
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

// ---- 実 cooked を読む(C# cook → PrefabCookHost → 'ZPFB' v5 → PrefabInstantiator の言語境界を実データで往復) ----
// SpeedSter の走者 Prefab(PF_Runner)は native の値に String(衝突プリセット)・float・ResourceRef の配列・子の Struct を持つ。
// cooked v4 までの経路では別の読み口(LoadTagged)を通っていた = PIE(SceneSync)と同じ読み口で読めることをここで確かめる。
// サンプルは git 管理外なので、cooked が無ければ SKIP(理由つき)。
namespace
{
	/** cooked の置き場から、native の値を持つ Prefab product を全部読む(版の合わない 'ZPFB' は oldVersion に数える)。 */
	struct CookedPrefabs final
	{
		std::vector<std::vector<std::byte>> entities{};
		uint32_t oldVersion{ 0 };
	};

	[[nodiscard]] CookedPrefabs ReadCookedPrefabs(const std::filesystem::path& directory)
	{
		CookedPrefabs result{};
		std::error_code error{};
		for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator{ directory, error })
		{
			if (!entry.is_regular_file() || entry.path().extension() != L".znasset")
			{
				continue;
			}
			const std::u8string path{ entry.path().u8string() };
			const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path.c_str()) };
			if (!header || !header->isProduct || header->assetTypeId != ResPrefab::kTypeId)
			{
				continue;
			}
			ProductStorage payload{};
			if (!ReadAssetPayload(path.c_str(), *header, payload))
			{
				continue;
			}
			const std::optional<ProductView<PrefabProduct>> view{ ProductView<PrefabProduct>::Open(payload.Bytes()) };
			if (!view)
			{
				continue;
			}
			const std::optional<Span<const uint8_t>> entities{ view->TryResolve(view->Root().entities) };
			if (!entities || entities->size() < 8)
			{
				continue;
			}
			uint32_t version{ 0 };
			std::memcpy(&version, entities->data() + 4, sizeof(version));
			if (version != kCookedEntitiesVersion)
			{
				++result.oldVersion;
				continue;
			}
			const auto* bytes{ reinterpret_cast<const std::byte*>(entities->data()) };
			result.entities.emplace_back(bytes, bytes + entities->size());
		}
		return result;
	}
}

TEST(PrefabSpawnTest, SpeedSterCookedRunnerReadsNativeValuesThroughTheSceneSyncReader)
{
	const std::filesystem::path repository{ zen::test::RepositoryRoot() };
	ASSERT_FALSE(repository.empty()) << "リポジトリのルート(AGENTS.md)をテスト exe の場所から見つけられない";
	const std::filesystem::path cookedDir{ repository / L"Samples/SpeedSter/Intermediate/Cooked" };
	std::error_code error{};
	if (!std::filesystem::is_directory(cookedDir, error))
	{
		GTEST_SKIP() << "SpeedSter の cooked が無い(zen --project Samples/SpeedSter/SpeedSter.znproj cook /Game/Prefabs/PF_Runner.znasset --runtime)";
	}
	const CookedPrefabs cooked{ ReadCookedPrefabs(cookedDir) };
	if (cooked.entities.empty())
	{
		GTEST_SKIP() << "SpeedSter の cooked Prefab が 'ZPFB' v" << kCookedEntitiesVersion << " でない(旧版 " << cooked.oldVersion
					 << " 件。cook ツールを今のソースでビルドして再 cook する)";
	}

	bool foundRunner{ false };
	for (const std::vector<std::byte>& entities : cooked.entities)
	{
		World world{};
		ResourceManager resources{};
		ResPrefab prefab{};
		prefab.SetCookedEntities(Span<const std::byte>{ entities.data(), entities.size() });
		const PrefabSpawnResult spawned{ SpawnPrefab(world, resources, prefab, EntityHandle{}, WorldTransform{}) };
		ASSERT_FALSE(spawned.entities.empty()) << "cooked v5 の Prefab を実体化できない";
		Entity* root{ world.GetEntity(spawned.root) };
		ASSERT_NE(root, nullptr);
		const CharacterControllerComponent* controller{ root->FindComponentByType<CharacterControllerComponent>() };
		if (controller == nullptr)
		{
			continue; // 走者以外の Prefab(PF_Block 等)
		}
		foundRunner = true;
		// String(#54 で PIE だけ落ちていた種類)。既定値も "Pawn" なので、既定と違う float も合わせて見る(値が読めている証拠)。
		const String& preset{ controller->CollisionPreset() };
		EXPECT_TRUE(preset.ToView() == StringView{ u8"Pawn" }) << reinterpret_cast<const char*>(preset.GetData());
		EXPECT_NEAR(controller->GetRadius(), 0.45f, 1.0e-5f); // build_level.py の RUNNER_RADIUS(既定と違う)
		// ResourceRef の配列(入力の文脈)。
		const PlayerInputComponent* input{ root->FindComponentByType<PlayerInputComponent>() };
		ASSERT_NE(input, nullptr);
		ASSERT_EQ(static_cast<int64_t>(input->Contexts().Num()), int64_t{ 1 });
		EXPECT_TRUE(input->Contexts()[0].GetResourceId().IsValid());
		// 子(見た目の球): Transform の Struct(スケール = 直径)と StaticMesh の ResourceRef。
		ASSERT_EQ(root->GetChildren().size(), 1u);
		Entity* body{ world.GetEntity(root->GetChildren()[0]) };
		ASSERT_NE(body, nullptr);
		const TransformComponent* transform{ body->FindComponentByType<TransformComponent>() };
		ASSERT_NE(transform, nullptr);
		EXPECT_NEAR(transform->GetLocalScale().GetX(), 0.9f, 1.0e-5f);
		const StaticMeshComponent* mesh{ body->FindComponentByType<StaticMeshComponent>() };
		ASSERT_NE(mesh, nullptr);
		EXPECT_TRUE(mesh->Mesh().GetResourceId().IsValid());
	}
	EXPECT_TRUE(foundRunner) << "cooked v5 の中に走者(CharacterControllerComponent を持つ Prefab)が無い";
}
