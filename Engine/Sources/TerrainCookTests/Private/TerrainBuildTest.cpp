#include <ZnTerrainCook/TerrainBuild.h>
#include <ZnTerrainCook/TerrainProduct.h>
#include <ZnTerrainCook/TerrainCook.products.generated.h> // ProductTraits<TerrainProduct>
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/ProductBlob.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <gtest/gtest.h>
#include <vector>
#include <ZenTesting/TempDirectory.h>

namespace
{
	using namespace zen;

	// 2×2 セクタ(513×513)の合成高さ場: h = sin(x*0.05) + cos(z*0.03) + x*0.001。
	std::vector<float> MakeField(uint32_t w, uint32_t h)
	{
		std::vector<float> f(static_cast<size_t>(w) * h);
		for (uint32_t z = 0; z < h; ++z)
			for (uint32_t x = 0; x < w; ++x)
				f[z * w + x] = std::sin(x * 0.05f) + std::cos(z * 0.03f) + x * 0.001f;
		return f;
	}

	TEST(TerrainBuild, SliceSharesBorderColumn)
	{
		const uint32_t w{ 513 }, h{ 513 };
		const std::vector<float> field{ MakeField(w, h) };
		std::vector<float> s00(257 * 257), s10(257 * 257);
		SliceTerrainSector(field.data(), w, h, 0, 0, s00.data());
		SliceTerrainSector(field.data(), w, h, 1, 0, s10.data());
		for (uint32_t j = 0; j < 257; ++j)
		{
			EXPECT_FLOAT_EQ(s00[j * 257 + 256], s10[j * 257 + 0]) << "row " << j;
		}
	}

	TEST(TerrainBuild, DownsampleKeepsBorderOnParentGrid)
	{
		const uint32_t w{ 513 }, h{ 513 };
		const std::vector<float> field{ MakeField(w, h) };
		std::vector<float> c[4]{ std::vector<float>(257 * 257), std::vector<float>(257 * 257),
			std::vector<float>(257 * 257), std::vector<float>(257 * 257) };
		SliceTerrainSector(field.data(), w, h, 0, 0, c[0].data());
		SliceTerrainSector(field.data(), w, h, 1, 0, c[1].data());
		SliceTerrainSector(field.data(), w, h, 0, 1, c[2].data());
		SliceTerrainSector(field.data(), w, h, 1, 1, c[3].data());
		std::vector<float> parent(257 * 257);
		DownsampleTerrainNode(c[0].data(), c[1].data(), c[2].data(), c[3].data(), parent.data());
		// 親 (i,j) = 全体格子の (2i, 2j)。
		for (uint32_t j = 0; j < 257; ++j)
			for (uint32_t i = 0; i < 257; ++i)
				ASSERT_FLOAT_EQ(parent[j * 257 + i], field[(2 * j) * w + 2 * i]) << i << "," << j;
		// 欠けた象限は隣の境界で埋まる(クラッシュせず有限)。
		DownsampleTerrainNode<float>(c[0].data(), nullptr, nullptr, nullptr, parent.data());
		EXPECT_TRUE(std::isfinite(parent[256 * 257 + 256]));
	}

	TEST(TerrainBuild, BuildNodesIsDeterministicAndHierarchical)
	{
		const uint32_t w{ 513 }, h{ 513 };
		const std::vector<float> field{ MakeField(w, h) };
		const TerrainNodeBuild a{ BuildTerrainNodes(field.data(), w, h, nullptr, 2, 2, 3) };
		const TerrainNodeBuild b{ BuildTerrainNodes(field.data(), w, h, nullptr, 2, 2, 3) };
		// LOD2: 1 / LOD1: 1 / LOD0: 4 = 6 ノード、ルート先頭。
		ASSERT_EQ(a.nodes.size(), 6u);
		EXPECT_EQ(a.rootCount, 1u);
		EXPECT_EQ(a.nodes[0].lod, 2u);
		EXPECT_EQ(a.nodes[1].lod, 1u);
		EXPECT_EQ(a.nodes[2].lod, 0u);
		EXPECT_EQ(a.nodes[1].childBase, 2u);
		EXPECT_EQ(a.nodes[2].childBase, kTerrainInvalidNode);
		for (size_t i = 0; i < a.nodes.size(); ++i)
		{
			EXPECT_EQ(a.nodeHeights[i], b.nodeHeights[i]);
			EXPECT_LE(a.nodes[i].minHeight, a.nodes[i].maxHeight);
		}
	}

	TEST(TerrainBuild, QuantizeRoundTripsWithinHalfStep)
	{
		const float src[]{ 0.0f, 10.0f, 5.0f, 2.5f };
		std::vector<uint16_t> q{};
		float mn{}, mx{};
		QuantizeTerrainHeights(Span<const float>{ src, 4 }, 0.0f, 10.0f, q, mn, mx);
		EXPECT_FLOAT_EQ(mn, 0.0f);
		EXPECT_FLOAT_EQ(mx, 10.0f);
		EXPECT_EQ(q[0], 0u);
		EXPECT_EQ(q[1], 65535u);
		EXPECT_NEAR(q[2] / 65535.0f * 10.0f, 5.0f, 10.0f / 65535.0f);
	}

	TEST(TerrainBuild, DecodeR16)
	{
		const uint8_t bytes[]{ 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x80, 0x01, 0x00 };
		uint32_t w{}, h{};
		std::vector<float> out{};
		ASSERT_TRUE(DecodeTerrainHeightSource(
			Span<const std::byte>{ reinterpret_cast<const std::byte*>(bytes), 8 },
			TerrainSourceFormat::R16, 2, 2, w, h, out));
		EXPECT_EQ(w, 2u);
		EXPECT_FLOAT_EQ(out[0], 0.0f);
		EXPECT_FLOAT_EQ(out[1], 1.0f);
		EXPECT_NEAR(out[2], 0.5f, 1.0e-4f);
		EXPECT_FALSE(DecodeTerrainHeightSource(
			Span<const std::byte>{ reinterpret_cast<const std::byte*>(bytes), 8 },
			TerrainSourceFormat::R16, 3, 3, w, h, out));
	}

	TEST(TerrainProduct, WriteAndOpenRoundTrip)
	{
		const zen::test::TempDirectory scratch{ "zen_terrain_roundtrip" };
		const std::filesystem::path path{ scratch / "zen_terrain_roundtrip.znasset" };
		TerrainNodeRecord nodes[2]{};
		nodes[0].lod = 1; nodes[0].childBase = 1; nodes[0].heightChunk = 0;
		nodes[1].lod = 0; nodes[1].heightChunk = 1; nodes[1].minHeight = -1.0f; nodes[1].maxHeight = 2.0f;
		TerrainLayerRecord layer{};
		layer.tilingMeters = 8.0f;
		const std::vector<std::byte> h0(257 * 257 * 2, std::byte{ 1 });
		const std::vector<std::byte> h1(257 * 257 * 2, std::byte{ 2 });
		const Span<const std::byte> bulks[2]{ { h0.data(), h0.size() }, { h1.data(), h1.size() } };
		TerrainProductWriteDesc desc{};
		desc.root.sectorsX = 1; desc.root.sectorsZ = 1; desc.root.lodCount = 2; desc.root.rootCount = 1;
		desc.root.heightScale = 3.0f;
		desc.nodes = Span<const TerrainNodeRecord>{ nodes, 2 };
		desc.layers = Span<const TerrainLayerRecord>{ &layer, 1 };
		desc.bulkChunks = Span<const Span<const std::byte>>{ bulks, 2 };
		Guid guid{}; guid.low = 0x1234; guid.high = 0x5678;
		ASSERT_TRUE(WriteTerrainProduct(reinterpret_cast<const char8_t*>(path.u8string().c_str()), guid, desc));

		const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(reinterpret_cast<const char8_t*>(path.u8string().c_str())) };
		ASSERT_TRUE(header.has_value());
		EXPECT_EQ(header->assetTypeId, AssetTypeIds::kTerrain);
		EXPECT_TRUE(header->isProduct);
		ASSERT_EQ(header->bulkChunks.size(), 2u);
		ProductStorage storage{};
		ASSERT_TRUE(ReadAssetPayload(reinterpret_cast<const char8_t*>(path.u8string().c_str()), *header, storage));
		const std::optional<ProductView<TerrainProduct>> view{ ProductView<TerrainProduct>::Open(storage.Bytes()) };
		ASSERT_TRUE(view.has_value());
		EXPECT_EQ(view->Root().sectorsX, 1u);
		EXPECT_FLOAT_EQ(view->Root().heightScale, 3.0f);
		const std::optional<Span<const TerrainNodeRecord>> n{ view->TryResolve(view->Root().nodes) };
		ASSERT_TRUE(n.has_value());
		ASSERT_EQ(n->size(), 2u);
		EXPECT_EQ((*n)[1].maxHeight, 2.0f);
		const std::optional<Span<const TerrainLayerRecord>> l{ view->TryResolve(view->Root().layers) };
		ASSERT_TRUE(l.has_value());
		EXPECT_FLOAT_EQ((*l)[0].tilingMeters, 8.0f);
		std::vector<std::byte> bulk{};
		ASSERT_TRUE(ReadAssetBulkChunk(reinterpret_cast<const char8_t*>(path.u8string().c_str()), header->bulkChunks[1], bulk));
		EXPECT_EQ(bulk.size(), h1.size());
		EXPECT_EQ(bulk[0], std::byte{ 2 });
		std::filesystem::remove(path);
	}
}
