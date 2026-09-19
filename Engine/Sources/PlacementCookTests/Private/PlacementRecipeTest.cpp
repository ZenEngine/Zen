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
