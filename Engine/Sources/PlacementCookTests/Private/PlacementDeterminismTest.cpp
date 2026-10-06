#include "TestWorld.h"
#include <ZnPlacementCook/PlacementBake.h>
#include <ZnPlacementCook/PlacementHash.h>
#include <ZnPlacementCook/PlacementViability.h>
#include <ZnCore/Hal/PlatformMisc.h>
#include <cstdio>
#include <cstdlib>
#include <gtest/gtest.h>

// 環境横断の決定性(§6.2「保証環境」)。固定入力の結果ハッシュを既知値として固定する。
// Debug/Profile・別 CPU・別 OS で同じ値になることが契約(値が変わる変更 = 焼き結果の破壊 = 意図的なら既知値を更新)。
// 既知値の取り方: テスト exe の引数 --placement-print-golden を付けて実行すると値を印字する
// (Zen-PlacementCookTests.exe --gtest_filter=PlacementDeterminism.* --placement-print-golden)。
namespace
{
	using namespace zen;
	using namespace zen::test;

	[[nodiscard]] PlacementBakeResult BakeReference(TestWorld& world, std::vector<PlacementLayerDesc>& layers)
	{
		world.Build(3, 3, [](float x, float z) { return 40.0f + 10.0f * std::sin(x * 0.02f) * std::cos(z * 0.017f) + (x > 250.0f ? (x - 250.0f) * 0.8f : 0.0f); }, 32);
		world.SetPaint0([](float x, float z) { return static_cast<uint8_t>((static_cast<int>(x / 16.0f) + static_cast<int>(z / 16.0f)) % 2 ? 255 : 128); });
		world.SetBiome([](float, float z) { return z < 200.0f ? 1 : 2; });
		layers = { MakeTreeLayer(0xA1, 4.0f), MakeTreeLayer(0xB2, 1.5f), MakeTreeLayer(0xC3, 6.0f) };
		layers[0].children = { 1 };
		layers[0].childCount = 3;
		layers[0].childOffsetMax = F(4.0f);
		layers[0].budget.maxPerSector = 30;
		layers[0].rules.yaw = PlacementYawMode::Slope;
		layers[1].density = F(1.5f);
		layers[1].species[0].colliderRadius = F(0.5f);
		layers[1].exclusionGroup = 2;
		layers[2].biomeId = 2;
		layers[2].footprintLog2 = 4;
		PlacementPresetParams p{};
		p.slopeMaxDeg = F(30.0f);
		p.densityLayer = PlacementWorldDataLayer::Paint0;
		layers[2].viability = BuildPresetPlacementViability(p);
		layers[2].species[0].sizeByViabilityMin = F(0.5f);
		layers[2].species[0].sizeByViabilityMax = F(1.5f);
		PlacementBakeInput input{};
		input.worldData = &world.view;
		input.layers = Span<const PlacementLayerDesc>{ layers.data(), layers.size() };
		input.seed = 20260915;
		return BakePlacementFull(input);
	}
}

TEST(PlacementDeterminism, GoldenHashesAreStable)
{
	// 純関数の既知値
	EXPECT_EQ(PlacementMix64(0x1234567887654321ull), 0xD74564DA8F0DE7FDull);
	EXPECT_EQ(MakePlacementCandidateId(Guid{ 0x0123456789ABCDEFull, 0xFEDCBA9876543210ull }, 3, 17, 251, 1, 0x55AAull), 0x68FE5D227ADC5856ull);
	EXPECT_EQ(PlacementRandomU32(0xABCDEFull, 7), 0x63E41F6Cu);
	EXPECT_EQ(PlacementValueNoise(F(3.7f), F(-1.2f), 42), 0x0000758C);
	TestWorld world{};
	std::vector<PlacementLayerDesc> layers{};
	const PlacementBakeResult r{ BakeReference(world, layers) };
	size_t count{ 0 };
	for (const PlacedSectorResult& s : r.sectors) count += s.instances.size();
	const uint64_t hash{ HashPlacementResult(r) };
	if (PlatformMisc::FindCommandLineOption(L"--placement-print-golden", nullptr, 0))
	{
		std::printf("golden: count=%zu hash=0x%016llX mix=0x%016llX id=0x%016llX rnd=0x%08X noise=0x%08X\n", count,
			static_cast<unsigned long long>(hash),
			static_cast<unsigned long long>(PlacementMix64(0x1234567887654321ull)),
			static_cast<unsigned long long>(MakePlacementCandidateId(Guid{ 0x0123456789ABCDEFull, 0xFEDCBA9876543210ull }, 3, 17, 251, 1, 0x55AAull)),
			PlacementRandomU32(0xABCDEFull, 7), static_cast<uint32_t>(PlacementValueNoise(F(3.7f), F(-1.2f), 42)));
	}
	EXPECT_GT(count, 100u);
	EXPECT_EQ(hash, 0xB471C0756EE5878Dull);
}
