#include <ZnEngine/Entity/ComponentValues.h> // WriteComponentValues(cooked の値 = ZTFS v2)
#include <ZnEngine/Entity/PrefabInstantiator.h> // kCookedEntitiesMagic / Version
#include <ZnWorldPartition/WorldPartitionSubsystem.h>
#include <ZnWorldPartitionCook/LevelPartitioner.h>

#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnEngine/Components/DirectionalLightComponent.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnFileSystem/Archive.h>
#include <ZnFileSystem/TaggedSerialization.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <functional>
#include <string>
#include <vector>

// cook の分割(cooked のレベル → 常時常駐 + セル)と、World への出し入れ(Docs/Design/WorldPartition.md §14.2 / §14.6)。
namespace zen::test
{
	using namespace zen::wp;

	namespace
	{
		constexpr uint32_t kCookedMagic{ kCookedEntitiesMagic }; // 'ZPFB'(PrefabInstantiator.h)
		constexpr uint32_t kCookedVersion{ kCookedEntitiesVersion }; // v5: 値は ZTFS v2

		const Guid kRock{ 0x1111, 0x1 };
		const Guid kHouse{ 0x2222, 0x2 };
		const Guid kRed{ 0x3333, 0x3 };

		/** 試験用の cooked のレベル('ZPFB')を組む。 */
		class CookedLevelBuilder final
		{
		public:
			struct Entity final
			{
				uint64_t id{ 0 };
				uint64_t parent{ 0 };
				std::string name{};
				Vector3f position{ 0.0f, 0.0f, 0.0f };
				bool transform{ true };
				Guid mesh{};
				std::vector<Guid> materials{};
				bool boxCollider{ false };
				bool directionalLight{ false };
			};

			void Add(Entity entity) { _entities.push_back(std::move(entity)); }

			[[nodiscard]] std::vector<std::byte> Build() const
			{
				BinaryWriter writer{ kCookedVersion };
				uint32_t magic{ kCookedMagic };
				uint32_t version{ kCookedVersion };
				uint32_t dependencies{ 0 };
				uint32_t count{ static_cast<uint32_t>(_entities.size()) };
				writer(magic, version, dependencies, count);
				uint64_t nextComponent{ 1000 };
				for (const Entity& entity : _entities)
				{
					uint64_t id{ entity.id };
					uint64_t parent{ entity.parent };
					int32_t index{ 0 };
					String name{ StringView{ reinterpret_cast<const char8_t*>(entity.name.c_str()), entity.name.size() } };
					uint8_t visible{ 1 };
					uint32_t components{ (entity.transform ? 1u : 0u) + (entity.mesh != Guid{} ? 1u : 0u) + (entity.boxCollider ? 1u : 0u)
						+ (entity.directionalLight ? 1u : 0u) };
					writer(id, parent, index, name, visible, components);
					const auto write = [&](const TypeInfo& type, const void* object)
					{
						String typeName{ type.GetName() };
						uint64_t componentId{ ++nextComponent };
						writer(typeName, componentId);
						{ std::vector<std::byte> cookedFields{ WriteComponentValues(object, type) }; writer(cookedFields); }
					};
					if (entity.transform)
					{
						TransformComponent transform{};
						transform.SetLocalTransform(entity.position, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
						write(TransformComponent::StaticTypeInfo(), &transform);
					}
					if (entity.mesh != Guid{})
					{
						StaticMeshComponent mesh{};
						mesh.SetMesh(TResourcePtr<ResStaticMesh>{ entity.mesh });
						for (const Guid& material : entity.materials)
						{
							mesh.OverrideMaterials().Add(TResourcePtr<ResMaterial>{ material });
						}
						write(StaticMeshComponent::StaticTypeInfo(), &mesh);
					}
					if (entity.boxCollider)
					{
						BoxColliderComponent box{};
						write(BoxColliderComponent::StaticTypeInfo(), &box);
					}
					if (entity.directionalLight)
					{
						DirectionalLightComponent light{};
						write(DirectionalLightComponent::StaticTypeInfo(), &light);
					}
				}
				return std::vector<std::byte>{ writer.GetData().begin(), writer.GetData().end() };
			}

		private:
			std::vector<Entity> _entities{};
		};

		[[nodiscard]] LevelPartitionSettings TwoGrids(const bool staticGeometry = true)
		{
			LevelPartitionSettings settings{};
			GridDesc small{};
			small.name = u8"Main";
			small.cellSize = 32.0f;
			small.loadingRange = 64.0f;
			GridDesc large{};
			large.name = u8"Large";
			large.cellSize = 128.0f;
			large.loadingRange = 384.0f;
			settings.grids = { small, large };
			settings.staticGeometry = staticGeometry;
			settings.meshBounds[kRock] = Aabb{ Vector3f{ -1.0f, 0.0f, -1.0f }, Vector3f{ 1.0f, 2.0f, 1.0f } };
			settings.meshBounds[kHouse] = Aabb{ Vector3f{ -30.0f, 0.0f, -30.0f }, Vector3f{ 30.0f, 10.0f, 30.0f } }; // 60 m = 細かい格子に入らない
			return settings;
		}

		/** 典型的なレベル: 岩(静的)× 2 セル・家(大きい)・柵(コライダー付き = エンティティの塊)・太陽(常時常駐)・親子。 */
		[[nodiscard]] std::vector<std::byte> SampleLevel()
		{
			CookedLevelBuilder level{};
			level.Add({ .id = 1, .name = "Sun", .position = Vector3f{ 0.0f, 100.0f, 0.0f }, .directionalLight = true });
			level.Add({ .id = 2, .name = "RockA", .position = Vector3f{ 10.0f, 0.0f, 10.0f }, .mesh = kRock, .materials = { kRed } });
			level.Add({ .id = 3, .name = "RockB", .position = Vector3f{ 100.0f, 0.0f, 10.0f }, .mesh = kRock });
			level.Add({ .id = 4, .name = "House", .position = Vector3f{ 200.0f, 0.0f, 200.0f }, .mesh = kHouse });
			level.Add({ .id = 5, .name = "Fence", .position = Vector3f{ 12.0f, 0.0f, 12.0f }, .mesh = kRock, .boxCollider = true });
			level.Add({ .id = 6, .name = "Group", .position = Vector3f{ 105.0f, 0.0f, 5.0f } });
			level.Add({ .id = 7, .parent = 6, .name = "Child", .position = Vector3f{ 1.0f, 0.0f, 1.0f }, .mesh = kRock });
			return level.Build();
		}

		[[nodiscard]] const CellDesc* FindCell(const WorldPartitionManifest& manifest, const uint16_t grid, const int32_t x, const int32_t z)
		{
			for (const CellDesc& cell : manifest.cells)
			{
				if (cell.key == CellKey{ grid, x, z })
				{
					return &cell;
				}
			}
			return nullptr;
		}

		[[nodiscard]] uint32_t CountEntities(const std::vector<std::byte>& cooked)
		{
			BinaryReader reader{ cooked, 0, kCookedVersion };
			uint32_t magic{ 0 };
			uint32_t version{ 0 };
			uint32_t dependencies{ 0 };
			reader(magic, version, dependencies);
			reader.Skip(static_cast<size_t>(dependencies) * 16);
			uint32_t count{ 0 };
			reader(count);
			return reader.HasError() ? 0xFFFFFFFFu : count;
		}
	}

	/**
	* 分割の振り分け: 太陽 = 常時常駐(許可リストに無い型)・岩 = 静的ジオメトリ(細かい格子)・家 = 粗い格子・
	* 柵(コライダー)と親子 = エンティティの塊。静的にした個体は Entity の列から消える。
	*/
	TEST(LevelPartition, SortsEntitiesIntoAlwaysLoadedStaticAndEntityChunks)
	{
		const std::vector<std::byte> cooked{ SampleLevel() };
		const LevelPartitionResult result{ PartitionCookedLevel({ cooked.data(), cooked.size() }, TwoGrids()) };
		ASSERT_TRUE(result.succeeded) << reinterpret_cast<const char*>(result.error.GetData());

		EXPECT_EQ(CountEntities(result.alwaysLoaded), 1u) << "常時常駐 = 太陽だけ";
		ASSERT_EQ(result.alwaysLoadedReport.size(), 1u);
		EXPECT_EQ(result.alwaysLoadedReport[0].reason, AlwaysLoadedReason::UnsupportedComponent);

		EXPECT_EQ(result.staticInstances, 3u) << "岩 A・岩 B・家";
		EXPECT_EQ(result.entityChunkRoots, 2u) << "柵・親子";

		const CellDesc* near{ FindCell(result.manifest, 0, 0, 0) }; // (10,10) と (12,12)
		ASSERT_NE(near, nullptr);
		ASSERT_EQ(near->staticGeometry.instances.size(), 1u);
		const StaticGeometryInstance& rock{ near->staticGeometry.instances[0] };
		EXPECT_EQ(near->staticGeometry.assets[rock.mesh], kRock);
		ASSERT_EQ(rock.materialOverrides.size(), 1u);
		EXPECT_EQ(near->staticGeometry.assets[rock.materialOverrides[0]], kRed);
		EXPECT_EQ(rock.stableId, 2u);
		EXPECT_EQ(CountEntities(near->entityChunk), 1u) << "柵はエンティティの塊";

		const CellDesc* house{ FindCell(result.manifest, 1, 1, 1) }; // (200,200) / 128
		ASSERT_NE(house, nullptr) << "大きい家は粗い格子";
		EXPECT_EQ(house->staticGeometry.instances.size(), 1u);
		EXPECT_FLOAT_EQ(house->bounds.max.GetX(), 230.0f);

		const CellDesc* group{ FindCell(result.manifest, 0, 3, 0) }; // 岩 B (100,10) と 親子 (105,5)-(106,6)
		ASSERT_NE(group, nullptr);
		EXPECT_EQ(group->staticGeometry.instances.size(), 1u) << "岩 B";
		EXPECT_EQ(CountEntities(group->entityChunk), 2u) << "親子はまとまりごとエンティティの塊(子だけ静的にしない)";

		// 目録の往復
		const std::vector<std::byte> saved{ SaveManifest(result.manifest) };
		WorldPartitionManifest loaded{};
		ASSERT_TRUE(LoadManifest({ saved.data(), saved.size() }, loaded));
		EXPECT_EQ(SaveManifest(loaded), saved);
		std::vector<std::byte> broken{ saved };
		broken.resize(broken.size() - 3);
		EXPECT_FALSE(LoadManifest({ broken.data(), broken.size() }, loaded));
		EXPECT_TRUE(loaded.cells.empty()) << "読めなかったのに途中まで残した";
	}

	/** 静的ジオメトリを切る(staticGeometry = false)と、同じ個体が全部エンティティの塊に入る(同等性の試験の入口)。 */
	TEST(LevelPartition, StaticGeometryCanBeTurnedOff)
	{
		const std::vector<std::byte> cooked{ SampleLevel() };
		const LevelPartitionResult result{ PartitionCookedLevel({ cooked.data(), cooked.size() }, TwoGrids(false)) };
		ASSERT_TRUE(result.succeeded);
		EXPECT_EQ(result.staticInstances, 0u);
		uint32_t entities{ 0 };
		for (const CellDesc& cell : result.manifest.cells)
		{
			EXPECT_TRUE(cell.staticGeometry.Empty());
			entities += cell.entityChunk.empty() ? 0 : CountEntities(cell.entityChunk);
		}
		EXPECT_EQ(entities + CountEntities(result.alwaysLoaded), 7u) << "個体が増えも減りもしない";
	}

	/** 格子が不正・入力が壊れていれば失敗(理由つき)。 */
	TEST(LevelPartition, RejectsBadInput)
	{
		const std::vector<std::byte> cooked{ SampleLevel() };
		LevelPartitionSettings unsorted{ TwoGrids() };
		std::swap(unsorted.grids[0], unsorted.grids[1]);
		EXPECT_FALSE(PartitionCookedLevel({ cooked.data(), cooked.size() }, unsorted).succeeded);
		std::vector<std::byte> truncated{ cooked };
		truncated.resize(truncated.size() / 2);
		const LevelPartitionResult broken{ PartitionCookedLevel({ truncated.data(), truncated.size() }, TwoGrids()) };
		EXPECT_FALSE(broken.succeeded);
		EXPECT_GT(broken.error.Len(), 0u);
	}

	namespace
	{
		class RecordingSink final : public IStaticGeometrySink
		{
		public:
			[[nodiscard]] const char8_t* SinkName() const noexcept override { return u8"Test"; }
			void AddCell(const uint32_t cell, const StaticGeometryChunk& chunk) override
			{
				ASSERT_TRUE(cells.emplace(cell, chunk.instances.size()).second) << "同じセルを 2 回登録した";
			}
			void RemoveCell(const uint32_t cell) override { ASSERT_EQ(cells.erase(cell), 1u) << "登録していないセルを外した"; }
			std::unordered_map<uint32_t, size_t> cells{};
		};

		[[nodiscard]] uint32_t CountLiveEntities(World& world, const WorldPartitionSubsystem& partition)
		{
			uint32_t live{ 0 };
			for (uint32_t cell{ 0 }; cell < partition.GetStreamer().CellCount(); ++cell)
			{
				for (const EntityHandle id : partition.GetCellEntities(cell))
				{
					live += world.GetEntity(id) != nullptr ? 1 : 0;
				}
			}
			return live;
		}
	}

	/**
	* World へ出し入れ: source の近くのセルだけ、エンティティの塊が spawn され、静的ジオメトリが受け手に届く。離れると
	* (同期点の後で)Entity が消え、受け手から外れる。往復しても二重登録・取り残しが無い。
	*/
	TEST(WorldPartitionSubsystem, StreamsEntityChunksAndStaticGeometry)
	{
		const std::vector<std::byte> cooked{ SampleLevel() };
		LevelPartitionResult result{ PartitionCookedLevel({ cooked.data(), cooked.size() }, TwoGrids()) };
		ASSERT_TRUE(result.succeeded);

		World world{};
		world.Subsystems().Register<WorldPartitionSubsystem>();
		(void)world.Subsystems().Initialize();
		WorldPartitionSubsystem& partition{ world.Subsystems().GetRequired<WorldPartitionSubsystem>() };
		ResourceManager resources{}; // 何も登録しない(参照は Guid のまま入る)
		partition.SetResourceManager(&resources);
		RecordingSink sink{};
		partition.RegisterStaticGeometrySink(&sink);
		ASSERT_TRUE(partition.Load(std::move(result.manifest)));

		const auto setSource = [&](const Vector3f& position)
		{
			StreamingSource source{};
			source.position = position;
			partition.SetSources({ &source, 1 });
			partition.FlushStreaming();
			world.FlushPendingDestroys();
		};
		setSource(Vector3f{ 10.0f, 0.0f, 10.0f }); // 近いセル(0,0)。(3,0) は 86 m で範囲外。家(粗い格子)は 240 m で範囲内
		EXPECT_EQ(sink.cells.size(), 2u) << "岩 A のセルと家のセル";
		EXPECT_EQ(partition.GetStaticGeometryWithoutSink(), 0u);
		EXPECT_TRUE(partition.IsStreamingCompleted());

		for (uint32_t round{ 0 }; round < 20; ++round)
		{
			setSource(Vector3f{ 5000.0f, 0.0f, 5000.0f }); // 全部の外
			EXPECT_TRUE(sink.cells.empty());
			EXPECT_EQ(CountLiveEntities(world, partition), 0u);
			setSource(Vector3f{ 100.0f, 0.0f, 10.0f }); // セル (3,0): 岩 B + 親子
			ASSERT_TRUE(partition.IsStreamingCompleted());
		}
		uint32_t groupCell{ 0xFFFFFFFFu };
		for (uint32_t cell{ 0 }; cell < partition.GetManifest()->cells.size(); ++cell)
		{
			if (partition.GetManifest()->cells[cell].key == CellKey{ 0, 3, 0 })
			{
				groupCell = cell;
			}
		}
		ASSERT_NE(groupCell, 0xFFFFFFFFu);
		ASSERT_EQ(partition.GetCellEntities(groupCell).size(), 1u) << "ルート(親子の親)だけを控える";
		const Entity* root{ world.GetEntity(partition.GetCellEntities(groupCell)[0]) };
		ASSERT_NE(root, nullptr);
		EXPECT_EQ(root->GetChildren().size(), 1u) << "子も一緒に spawn された";

		partition.UnregisterStaticGeometrySink(&sink);
		EXPECT_TRUE(sink.cells.empty()) << "受け手を外したら登録を全部外す";
		partition.Unload();
		world.FlushPendingDestroys();
		world.Subsystems().Deinitialize();
	}
}
