#include "TestWorld.h"
#include <ZnPlacementCook/PlacementBake.h>
#include <ZnPlacementCook/PlacementProduct.h>
#include <ZnPlacementCook/PlacementRecipe.h>
#include <ZnPlacementCook/PlacementCook.products.generated.h>
#include <cmath>
#include <cstring>
#include <optional>
#include <gtest/gtest.h>

// レシピ('PLRC')の往復と、product の厳密チャンクからの結果復元(差分再焼きの「前回結果」)。
namespace
{
	using namespace zen;
	using namespace zen::test;

	bool ReadBuildChunk(void* context, const uint32_t chunkIndex, std::vector<std::byte>& out)
	{
		const PlacementProductBuild* build{ static_cast<const PlacementProductBuild*>(context) };
		if (chunkIndex >= build->bulks.size())
		{
			return false;
		}
		out = build->bulks[chunkIndex];
		return true;
	}
}

TEST(PlacementRecipe, RoundTripPreservesLayersAndHash)
{
	std::vector<PlacementLayerDesc> layers{ MakeTreeLayer(0x11, 3.0f), MakeTreeLayer(0x22, 1.0f) };
	layers[0].children = { 1 };
	layers[0].childCount = 3;
	layers[0].childOffsetMax = F(4.0f);
	layers[0].rootPatchRadius = F(1.0f);
	layers[0].rootPatchHeight = F(0.2f);
	layers[0].budget.maxPerSector = 12;
	layers[0].budget.qualityTier = 1;
	layers[0].biomeId = 3;
	layers[0].biomeLayer = static_cast<uint8_t>(PlacementWorldDataLayer::Paint1); // バイオーム表が Id 属性を指す場合
	layers[0].rules.collision = PlacementCollision::Static;
	layers[0].rules.yaw = PlacementYawMode::Slope;
	layers[1].essential = true;
	layers[1].exclusionGroup = 7;
	layers[1].viability.curvePoints = { 0, 0, F(1.0f), kFixedOne };
	PlacementInstr curve{};
	curve.op = PlacementOpCode::Curve;
	curve.dst = 2;
	curve.a = 0;
	curve.p0 = 0;
	curve.p1 = 2;
	layers[1].viability.instrs.insert(layers[1].viability.instrs.begin(), curve);
	const std::vector<std::byte> bytes{ WritePlacementRecipe(Span<const PlacementLayerDesc>{ layers.data(), layers.size() }) };
	std::vector<PlacementLayerDesc> read{};
	ASSERT_TRUE(ReadPlacementRecipe(Span<const std::byte>{ bytes.data(), bytes.size() }, read));
	ASSERT_EQ(read.size(), 2u);
	EXPECT_EQ(HashPlacementLayers(Span<const PlacementLayerDesc>{ read.data(), read.size() }),
		HashPlacementLayers(Span<const PlacementLayerDesc>{ layers.data(), layers.size() }));
	EXPECT_EQ(read[0].children.size(), 1u);
	EXPECT_EQ(read[0].childCount, 3u);
	EXPECT_EQ(read[1].viability.curvePoints.size(), 4u);
	EXPECT_EQ(read[1].viability.instrs.front().op, PlacementOpCode::Curve);
	EXPECT_EQ(read[0].biomeId, 3u);
	EXPECT_EQ(read[0].biomeLayer, static_cast<uint8_t>(PlacementWorldDataLayer::Paint1));
	EXPECT_EQ(read[1].biomeLayer, static_cast<uint8_t>(PlacementWorldDataLayer::BiomeId));
	// v1(biomeLayer の欄が無い = pad)も読める: バイオームは専用の BiomeId 層に固定。
	{
		std::vector<std::byte> v1{ bytes };
		const uint32_t one{ 1 };
		std::memcpy(v1.data() + 4, &one, sizeof(one));
		std::vector<PlacementLayerDesc> old{};
		ASSERT_TRUE(ReadPlacementRecipe(Span<const std::byte>{ v1.data(), v1.size() }, old));
		EXPECT_EQ(old[0].biomeId, 3u);
		EXPECT_EQ(old[0].biomeLayer, static_cast<uint8_t>(PlacementWorldDataLayer::BiomeId));
	}
	// 範囲外の層 = 壊れた入力(offset 42 = magic/version/count 12 + guid 16 + lattice 4 + tier..biomeId 4 + density 4 + exclusion 2)
	{
		std::vector<std::byte> bad{ bytes };
		ASSERT_EQ(static_cast<uint8_t>(bad[42]), static_cast<uint8_t>(PlacementWorldDataLayer::Paint1));
		bad[42] = std::byte{ 200 };
		std::vector<PlacementLayerDesc> rejected{};
		EXPECT_FALSE(ReadPlacementRecipe(Span<const std::byte>{ bad.data(), bad.size() }, rejected));
	}
	// 壊れた入力
	std::vector<std::byte> truncated(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(bytes.size() / 2));
	EXPECT_FALSE(ReadPlacementRecipe(Span<const std::byte>{ truncated.data(), truncated.size() }, read));
	std::vector<std::byte> badMagic{ bytes };
	badMagic[0] = std::byte{ 0 };
	EXPECT_FALSE(ReadPlacementRecipe(Span<const std::byte>{ badMagic.data(), badMagic.size() }, read));
}

TEST(PlacementRecipe, ProductExactChunkRestoresResultForIncrementalBake)
{
	TestWorld world{};
	world.Build(3, 2, [](float x, float z) { return 25.0f + 2.0f * std::sin(x * 0.04f) + 1.5f * std::cos(z * 0.03f); }, 32);
	std::vector<PlacementLayerDesc> layers{ MakeTreeLayer(0x31, 4.0f), MakeTreeLayer(0x32, 1.0f) };
	layers[0].children = { 1 };
	layers[0].childCount = 2;
	layers[0].childOffsetMax = F(3.0f);
	layers[1].species[0].colliderRadius = F(0.4f);
	layers[1].exclusionGroup = 2;
	PlacementBakeInput input{};
	input.worldData = &world.view;
	input.layers = Span<const PlacementLayerDesc>{ layers.data(), layers.size() };
	input.seed = 77;
	const PlacementBakeResult baked{ BakePlacementFull(input) };
	const PlacementProductBuild build{ WritePlacementProduct(baked, input.layers, Guid{ 1, 2 }, 0.0f, 0.0f, 0.0f, 77) };
	// blob を整列コピーで開き、厳密チャンクから復元 → 元の結果とバイト同一。
	std::vector<std::byte> aligned(build.blob.size() + kProductAlignment);
	std::byte* base{ aligned.data() };
	while (reinterpret_cast<uintptr_t>(base) % kProductAlignment != 0) ++base;
	std::memcpy(base, build.blob.data(), build.blob.size());
	const std::optional<ProductView<PlacementProduct>> view{ ProductView<PlacementProduct>::Open(Span<const std::byte>{ base, build.blob.size() }) };
	ASSERT_TRUE(view.has_value());
	PlacementBakeResult restored{};
	ASSERT_TRUE(DecodePlacementProductResult(view->Root(), *view->TryResolve(view->Root().sectors), *view->TryResolve(view->Root().types),
		&ReadBuildChunk, const_cast<PlacementProductBuild*>(&build), restored));
	EXPECT_TRUE(PlacementResultsEqual(baked, restored));
	EXPECT_EQ(HashPlacementResult(baked), HashPlacementResult(restored));
	// 復元した「前回結果」を土台に差分再焼き == 全体再焼き
	world.Bump(200.0f, 100.0f, 25.0f, 4.0f);
	std::vector<uint32_t> dirty{}, expanded{};
	for (uint32_t s = 0; s < restored.sectors.size(); ++s)
	{
		if (HashPlacementSectorInput(input, restored.sectors[s].sectorX, restored.sectors[s].sectorZ) != restored.sectors[s].inputHash)
		{
			dirty.push_back(s);
		}
	}
	ASSERT_FALSE(dirty.empty());
	ExpandPlacementDirtySectors(3, 2, Span<const uint32_t>{ dirty.data(), dirty.size() }, expanded);
	BakePlacementSectors(input, Span<const uint32_t>{ expanded.data(), expanded.size() }, restored);
	EXPECT_TRUE(PlacementResultsEqual(restored, BakePlacementFull(input)));
}
