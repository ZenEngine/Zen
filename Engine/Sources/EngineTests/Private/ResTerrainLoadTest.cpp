#include <gtest/gtest.h>

#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Assets/ResTerrain.h>
#include <ZnTerrainCook/TerrainBuild.h>
#include <ZnTerrainCook/TerrainProduct.h>
#include <ZnAsset/AssetFile.h>
#include <ZnCore/Misc/Guid.h>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>
#include <ZenTesting/TempDirectory.h>

// cook(純関数 + WriteTerrainProduct)→ ResourceManager::LoadSync<ResTerrain> の往復。
// product view / childBase 規約 / 遅延 bulk 読み / 物理高さの常駐と Evict を検証する。
namespace
{
	class ResTerrainLoadTest : public ::testing::Test
	{
	protected:
		void SetUp() override
		{
			_dir = _scratch.Path();
			std::filesystem::create_directories(_dir);
			_manager.RegisterResourceType<zen::ResTerrain>();
		}
		void TearDown() override
		{
			std::error_code ec{};
			std::filesystem::remove_all(_dir, ec);
		}

		zen::test::TempDirectory _scratch{ "zen_terrain_load" }; // 実行ごとに一意(random_seed はシャッフル無しだと 0)
		std::filesystem::path _dir{};
		zen::ResourceManager _manager{};
	};

	TEST_F(ResTerrainLoadTest, CookedProductLoadsAndExposesNodes)
	{
		// 2×2 セクタ(513²)の合成高さ場を cook する(cooker main.cpp と同じ手順)。
		const uint32_t w{ 513 }, h{ 513 };
		std::vector<float> field(static_cast<size_t>(w) * h);
		for (uint32_t z = 0; z < h; ++z)
			for (uint32_t x = 0; x < w; ++x)
				field[z * w + x] = 10.0f * std::sin(x * 0.02f) + 5.0f * std::cos(z * 0.03f);
		const zen::TerrainNodeBuild build{ zen::BuildTerrainNodes(field.data(), w, h, nullptr, 2, 2, 3) };
		float mn{}, mx{};
		zen::ComputeTerrainHeightRange(zen::Span<const float>{ field.data(), field.size() }, mn, mx);

		std::vector<zen::TerrainNodeRecord> nodes{ build.nodes };
		std::vector<std::vector<std::byte>> storage{};
		for (size_t i = 0; i < nodes.size(); ++i)
		{
			std::vector<uint16_t> q{};
			float nmn{}, nmx{};
			zen::QuantizeTerrainHeights(zen::Span<const float>{ build.nodeHeights[i].data(), build.nodeHeights[i].size() },
				mn, mx - mn, q, nmn, nmx);
			nodes[i].heightChunk = static_cast<uint32_t>(storage.size());
			storage.emplace_back(reinterpret_cast<const std::byte*>(q.data()),
				reinterpret_cast<const std::byte*>(q.data()) + q.size() * 2);
		}
		std::vector<std::byte> physics{};
		for (size_t i = 0; i < nodes.size(); ++i)
		{
			if (nodes[i].lod != 0) continue;
			const auto& src{ build.nodeHeights[i] };
			physics.insert(physics.end(), reinterpret_cast<const std::byte*>(src.data()),
				reinterpret_cast<const std::byte*>(src.data()) + src.size() * sizeof(float));
		}
		const uint32_t physicsChunk{ static_cast<uint32_t>(storage.size()) };
		storage.push_back(std::move(physics));
		std::vector<zen::Span<const std::byte>> bulks{};
		for (const auto& b : storage) bulks.emplace_back(b.data(), b.size());

		zen::TerrainProductWriteDesc desc{};
		desc.root.sectorsX = 2;
		desc.root.sectorsZ = 2;
		desc.root.lodCount = 3;
		desc.root.rootCount = build.rootCount;
		desc.root.heightOffset = mn;
		desc.root.heightScale = mx - mn;
		desc.root.physicsChunk = physicsChunk;
		desc.nodes = zen::Span<const zen::TerrainNodeRecord>{ nodes.data(), nodes.size() };
		desc.bulkChunks = zen::Span<const zen::Span<const std::byte>>{ bulks.data(), bulks.size() };
		const zen::ResourceId guid{ zen::Guid::Generate() };
		const std::u8string path{ (_dir / "terrain.znasset").u8string() };
		ASSERT_TRUE(zen::WriteTerrainProduct(path.c_str(), guid.value, desc));

		// ---- ロード ----
		_manager.RegisterAssetPath(guid, path);
		const zen::TResourcePtr<zen::ResTerrain> terrain{ _manager.LoadSync<zen::ResTerrain>(guid) };
		ASSERT_TRUE(terrain.IsValid());
		ASSERT_TRUE(terrain->IsLoaded());
		EXPECT_EQ(terrain->Nodes().size(), 6u);        // LOD2:1 + LOD1:1 + LOD0:4
		EXPECT_EQ(terrain->Product()->rootCount, 1u);
		EXPECT_EQ(terrain->GridWidth(0), 2u);
		EXPECT_EQ(terrain->GridWidth(2), 1u);
		// childBase 規約: root(0) の子は LOD1 の (0,0)=1、LOD1 の子は LOD0 の 2..5。
		EXPECT_EQ(terrain->ChildIndex(0, 0, 0), 1u);
		EXPECT_EQ(terrain->ChildIndex(0, 1, 0), zen::kTerrainInvalidNode); // LOD1 格子は 1×1
		EXPECT_EQ(terrain->ChildIndex(1, 0, 0), 2u);
		EXPECT_EQ(terrain->ChildIndex(1, 1, 0), 3u);
		EXPECT_EQ(terrain->ChildIndex(1, 0, 1), 4u);
		EXPECT_EQ(terrain->ChildIndex(1, 1, 1), 5u);
		EXPECT_EQ(terrain->ChildIndex(2, 0, 0), zen::kTerrainInvalidNode); // 葉

		// 遅延 bulk 読み: ノード高さ(u16)が量子化前の値へ復元できる。
		std::vector<uint16_t> heights{};
		ASSERT_TRUE(terrain->ReadNodeHeights(2, heights));
		ASSERT_EQ(heights.size(), 257u * 257u);
		const float restored{ mn + heights[0] / 65535.0f * (mx - mn) };
		EXPECT_NEAR(restored, field[0], (mx - mn) / 65535.0f + 1e-4f);
		std::vector<uint8_t> materials{};
		EXPECT_FALSE(terrain->ReadNodeMaterialIds(2, materials)); // マテリアル無し

		// 物理高さ: 初回で常駐 → Evict で解放。
		EXPECT_FALSE(terrain->HasBulkResident());
		const zen::Span<const float> physicsHeights{ terrain->PhysicsHeights() };
		ASSERT_EQ(physicsHeights.size(), 4u * 257u * 257u);
		EXPECT_FLOAT_EQ(physicsHeights[0], field[0]);
		EXPECT_TRUE(terrain->HasBulkResident());
		_manager.EvictCpuBulk(guid);
		EXPECT_FALSE(terrain->HasBulkResident());
	}
	// 地形レイヤーの依存テクスチャ(VideoMemoryBudget.md §8.2): cook が ImportMap へ Soft + FullMipResidency で列挙する
	// (Hard にしない = テクスチャが欠けても地形は使える)。重複・無効な参照は書かない。
	TEST_F(ResTerrainLoadTest, LayerTexturesAreListedAsSoftImportsWithFullMipUsage)
	{
		const zen::Guid albedo{ zen::Guid::Generate() };
		const zen::Guid normal{ zen::Guid::Generate() };
		std::vector<zen::TerrainLayerRecord> layers(2);
		layers[0].albedo = albedo;
		layers[0].normal = normal;
		layers[1].albedo = albedo; // 同じテクスチャを別の層でも使う
		zen::TerrainProductWriteDesc desc{};
		desc.layers = zen::Span<const zen::TerrainLayerRecord>{ layers.data(), layers.size() };
		const std::u8string path{ (_dir / "layers.znasset").u8string() };
		ASSERT_TRUE(zen::WriteTerrainProduct(path.c_str(), zen::Guid::Generate(), desc));
		const std::optional<zen::AssetFileHeader> header{ zen::ReadAssetFileHeader(path.c_str()) };
		ASSERT_TRUE(header.has_value());
		ASSERT_EQ(header->imports.size(), 2u) << "重複 / 無効な参照を書いた";
		for (const zen::AssetImportRow& row : header->imports)
		{
			EXPECT_TRUE(row.guid == albedo || row.guid == normal);
			EXPECT_EQ(row.kind, zen::AssetRefKind::Soft);
			EXPECT_EQ(row.usage, zen::AssetRefUsage::FullMipResidency);
		}
		EXPECT_TRUE(header->HardImportGuids().empty()) << "Hard にすると欠けたテクスチャで地形ごと使えなくなる";
	}
}
