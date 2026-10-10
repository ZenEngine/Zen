#include <ZnWorldPartition/WorldPartitionSubsystem.h>

#include <ZnAsset/AssetFile.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Entity/World.h>

#include <gtest/gtest.h>

#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

// セル単位の資産の読み込みと解放(Docs/Design/WorldPartition.md §15)。実物の ResourceManager に試験用の .znasset を読ませる。
namespace zen::test
{
	using namespace zen::wp;

	namespace
	{
		struct CellTestAsset final : Resource
		{
			ZN_ASSET_TYPE(u8"Test.WpCellAsset");
			bool LoadProduct(ResourceLoadContext&) override { return true; }
		};

		class CellAssetStreamingTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				const auto* info{ ::testing::UnitTest::GetInstance()->current_test_info() };
				_dir = std::filesystem::path{ ::testing::TempDir() } / "ZenWpCellAssets" / info->name();
				std::filesystem::create_directories(_dir);
				_resources.RegisterResourceType<CellTestAsset>();
				_world.Subsystems().Register<WorldPartitionSubsystem>();
				(void)_world.Subsystems().Initialize();
				_partition = &_world.Subsystems().GetRequired<WorldPartitionSubsystem>();
				_partition->SetResourceManager(&_resources);
			}

			void TearDown() override
			{
				_partition->Unload();
				_world.Subsystems().Deinitialize();
				std::error_code ec{};
				std::filesystem::remove_all(_dir, ec);
			}

			/** 試験用の資産(imports = Hard の依存)を書いて登録する。 */
			[[nodiscard]] Guid Asset(const char* name, std::vector<Guid> imports = {})
			{
				const Guid id{ Guid::Generate() };
				AssetFileHeader header{};
				header.assetGuid = id;
				header.assetTypeId = CellTestAsset::kTypeId;
				for (const Guid& import : imports)
				{
					header.imports.push_back(AssetImportRow{ .guid = import, .kind = AssetRefKind::Hard });
				}
				const std::byte payload[4]{};
				const std::u8string path{ (_dir / name).u8string() };
				EXPECT_TRUE(SaveAssetFile(path.c_str(), header, Span<const std::byte>{ payload, sizeof(payload) }));
				_resources.RegisterAssetPath(ResourceId{ id }, path);
				return id;
			}

			/** 一列のセル(x = 0..n-1。100 m・ロード距離 150 m)。セル i の依存 = deps[i]。 */
			void LoadRow(const std::vector<std::vector<Guid>>& deps)
			{
				WorldPartitionManifest manifest{};
				GridDesc grid{};
				grid.cellSize = 100.0f;
				grid.loadingRange = 150.0f;
				manifest.grids.push_back(grid);
				for (size_t x{ 0 }; x < deps.size(); ++x)
				{
					CellDesc cell{};
					cell.key = CellKey{ 0, static_cast<int32_t>(x), 0 };
					cell.bounds = Aabb::Point(Vector3f{ x * 100.0f + 50.0f, 0.0f, 50.0f });
					cell.dependencies = deps[x];
					manifest.cells.push_back(std::move(cell));
				}
				ASSERT_TRUE(_partition->Load(std::move(manifest)));
			}

			/** source を置いて目標まで進め、待ちを越えるまで回す(外す候補の評価まで)。 */
			void StandAt(const float x)
			{
				StreamingSource source{};
				source.position = Vector3f{ x, 0.0f, 50.0f };
				_partition->SetSources({ &source, 1 });
				_partition->FlushStreaming();
				for (uint32_t i{ 0 }; i < 3; ++i)
				{
					_partition->Update();
				}
			}

			[[nodiscard]] bool Loaded(const Guid& id) const
			{
				return _resources.GetState(ResourceId{ id }) == ResourceState::ReadyWithHardDeps;
			}

			std::filesystem::path _dir{};
			ResourceManager _resources{};
			World _world{};
			WorldPartitionSubsystem* _partition{ nullptr };
		};
	}

	/** セルを捨てると、そのセルだけが使っていた資産は閉包ごと外れる(材質 → テクスチャ)。戻れば読み直す。 */
	TEST_F(CellAssetStreamingTest, LeavingCellUnloadsItsAssetsAndReturningReloads)
	{
		const Guid texture{ Asset("t.znasset") };
		const Guid material{ Asset("m.znasset", { texture }) };
		LoadRow({ { material }, {}, {}, {}, {}, {}, {} });
		EXPECT_FALSE(Loaded(material)) << "前提: セルの依存はレベルと一緒には読まれない";

		StandAt(50.0f);
		EXPECT_TRUE(Loaded(material));
		EXPECT_TRUE(Loaded(texture)) << "閉包(テクスチャ)も読まれる";
		EXPECT_EQ(_partition->GetAssetStats().leasedAssets, 2u);

		StandAt(650.0f); // セル 0 から 600 m
		EXPECT_FALSE(Loaded(material)) << "離れたのに外れていない";
		EXPECT_FALSE(Loaded(texture)) << "閉包が外れていない";
		EXPECT_EQ(_partition->GetAssetStats().leasedAssets, 0u);
		EXPECT_EQ(_partition->GetAssetStats().unloadedTotal, 2u);

		StandAt(50.0f);
		EXPECT_TRUE(Loaded(material)) << "戻ったのに読み直していない";
		EXPECT_TRUE(Loaded(texture));
	}

	/** 別のセルがまだ使う資産(共有のテクスチャ)は外さない。そのセルも捨てれば外れる。 */
	TEST_F(CellAssetStreamingTest, SharedDependencyStaysWhileAnotherCellUsesIt)
	{
		const Guid texture{ Asset("t.znasset") };
		const Guid materialA{ Asset("a.znasset", { texture }) };
		const Guid materialB{ Asset("b.znasset", { texture }) };
		// セル 0 = A、セル 3 = B。x = 200 なら両方(距離 100)
		LoadRow({ { materialA }, {}, {}, { materialB }, {}, {}, {}, {}, {}, {} });
		StandAt(200.0f);
		ASSERT_TRUE(Loaded(materialA));
		ASSERT_TRUE(Loaded(materialB));

		StandAt(450.0f); // セル 0 は 350 m(外れる)・セル 3 は 0 m
		EXPECT_FALSE(Loaded(materialA));
		EXPECT_TRUE(Loaded(texture)) << "B がまだ使うテクスチャを外した";
		EXPECT_TRUE(Loaded(materialB));

		StandAt(950.0f);
		EXPECT_FALSE(Loaded(materialB));
		EXPECT_FALSE(Loaded(texture));
	}

	/** 外すまでの待ちの間に戻ってきたら外さない(借り直した資産は候補から落とす)。参照(ピン)が残る資産も外さない。 */
	TEST_F(CellAssetStreamingTest, ReturningBeforeDelayOrHeldReferenceKeepsAssets)
	{
		const Guid mesh{ Asset("mesh.znasset") };
		const Guid held{ Asset("held.znasset") };
		LoadRow({ { mesh, held }, {}, {}, {}, {}, {}, {} });
		StandAt(50.0f);
		ASSERT_TRUE(Loaded(mesh));
		const TResourcePtr<CellTestAsset> pin{ _resources.TryGet<CellTestAsset>(ResourceId{ held }) }; // ゲームが持っている参照
		ASSERT_TRUE(pin.IsValid());

		// 離れる → 待ちの途中(Update 1 回)で戻る
		StreamingSource away{};
		away.position = Vector3f{ 650.0f, 0.0f, 50.0f };
		_partition->SetSources({ &away, 1 });
		_partition->FlushStreaming();
		EXPECT_EQ(_partition->GetAssetStats().pendingUnloads, 2u);
		StandAt(50.0f);
		EXPECT_TRUE(Loaded(mesh)) << "待ちの間に戻ったのに外した";

		StandAt(650.0f);
		EXPECT_FALSE(Loaded(mesh));
		EXPECT_TRUE(Loaded(held)) << "参照が残っている資産を外した";
	}
}
