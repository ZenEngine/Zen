#include "TestWorld.h"
#include <ZnPlacementCook/PlacementBake.h>
#include <algorithm>
#include <random>
#include <gtest/gtest.h>

// ゲート(§6.1/§9 L2.5): 差分再焼き == 全体再焼き(バイト一致)。ランダム編集列(地形変更・台帳・レイヤー変更)で比較。
namespace
{
	using namespace zen;
	using namespace zen::test;

	void DirtyFromHashes(const PlacementBakeInput& input, const PlacementBakeResult& previous, std::vector<uint32_t>& outDirty)
	{
		outDirty.clear();
		for (uint32_t s = 0; s < previous.sectors.size(); ++s)
		{
			const int32_t sx{ static_cast<int32_t>(s % previous.sectorsX) }, sz{ static_cast<int32_t>(s / previous.sectorsX) };
			if (HashPlacementSectorInput(input, sx, sz) != previous.sectors[s].inputHash)
			{
				outDirty.push_back(s);
			}
		}
	}
}

TEST(PlacementIncremental, ExpandDirtyAddsPhaseBNeighboursOfPhaseA)
{
	std::vector<uint32_t> out{};
	const uint32_t dirtyA[]{ 0 }; // (0,0) = 相 A
	ExpandPlacementDirtySectors(3, 3, Span<const uint32_t>{ dirtyA, 1 }, out);
	// 近傍 (1,0)=1 B, (0,1)=3 B, (1,1)=4 A → 追加は 1 と 3
	ASSERT_EQ(out.size(), 3u);
	EXPECT_EQ(out[0], 0u);
	EXPECT_EQ(out[1], 1u);
	EXPECT_EQ(out[2], 3u);
	const uint32_t dirtyB[]{ 1 }; // (1,0) = 相 B → 自分だけ
	ExpandPlacementDirtySectors(3, 3, Span<const uint32_t>{ dirtyB, 1 }, out);
	ASSERT_EQ(out.size(), 1u);
	EXPECT_EQ(out[0], 1u);
}

TEST(PlacementIncremental, RandomEditSequenceMatchesFullBake)
{
	std::mt19937 rng{ 1234 };
	TestWorld world{};
	world.Build(4, 3, [](float x, float z) { return 25.0f + 4.0f * std::sin(x * 0.03f) + 3.0f * std::cos(z * 0.05f); }, 32);
	std::vector<PlacementLayerDesc> layers{ MakeTreeLayer(1, 5.0f), MakeTreeLayer(2, 1.0f) };
	layers[0].children = { 1 };
	layers[0].childCount = 3;
	layers[0].childOffsetMax = F(5.0f);
	layers[1].density = F(2.0f);
	layers[1].species[0].colliderRadius = F(0.6f);
	layers[1].exclusionGroup = 3;
	layers[0].budget.maxPerSector = 40;
	std::vector<PlacementOverride> overrides{};
	PlacementBakeInput input{};
	input.worldData = &world.view;
	input.layers = Span<const PlacementLayerDesc>{ layers.data(), layers.size() };
	input.overrides = Span<const PlacementOverride>{ overrides.data(), overrides.size() };
	input.seed = 99;
	PlacementBakeResult incremental{ BakePlacementFull(input) };
	std::uniform_real_distribution<float> ux{ 0.0f, 512.0f }, uz{ 0.0f, 384.0f };
	for (int step = 0; step < 12; ++step)
	{
		const int kind{ static_cast<int>(rng() % 3) };
		if (kind == 0)
		{
			world.Bump(ux(rng), uz(rng), 20.0f + static_cast<float>(rng() % 40), static_cast<float>(rng() % 20) - 10.0f);
		}
		else if (kind == 1)
		{
			// 台帳: 既存個体を消す/固定する
			const PlacedSectorResult& s{ incremental.sectors[rng() % incremental.sectors.size()] };
			if (!s.instances.empty())
			{
				const PlacedInstanceResult& inst{ s.instances[rng() % s.instances.size()] };
				PlacementOverride o{};
				o.candidateId = inst.candidateId;
				o.layerIndex = inst.layerIndex;
				o.speciesIndex = inst.speciesIndex;
				o.currentSectorX = s.sectorX;
				o.currentSectorZ = s.sectorZ;
				o.x = inst.x + F(1.0f);
				o.y = inst.y;
				o.z = inst.z;
				o.scale = inst.scale;
				o.rotation = inst.rotation;
				o.seed = inst.seed;
				o.op = (rng() & 1) ? PlacementOverrideOp::Delete : PlacementOverrideOp::Move;
				overrides.push_back(o);
			}
		}
		else
		{
			layers[0].density = F(2.0f + static_cast<float>(rng() % 6));
			layers[0].rules.scaleMax = F(1.0f + static_cast<float>(rng() % 5) * 0.1f);
		}
		input.overrides = Span<const PlacementOverride>{ overrides.data(), overrides.size() };
		std::vector<uint32_t> dirty{}, expanded{};
		DirtyFromHashes(input, incremental, dirty);
		ExpandPlacementDirtySectors(incremental.sectorsX, incremental.sectorsZ, Span<const uint32_t>{ dirty.data(), dirty.size() }, expanded);
		BakePlacementSectors(input, Span<const uint32_t>{ expanded.data(), expanded.size() }, incremental);
		const PlacementBakeResult full{ BakePlacementFull(input) };
		ASSERT_TRUE(PlacementResultsEqual(incremental, full)) << "step " << step << " kind " << kind << " dirty " << dirty.size() << " expanded " << expanded.size();
		ASSERT_EQ(HashPlacementResult(incremental), HashPlacementResult(full));
	}
}

TEST(PlacementIncremental, UntouchedSectorsKeepTheirInstances)
{
	TestWorld world{};
	world.Build(4, 4, [](float, float) { return 30.0f; }, 32);
	std::vector<PlacementLayerDesc> layers{ MakeTreeLayer(1, 3.0f) };
	PlacementBakeInput input{};
	input.worldData = &world.view;
	input.layers = Span<const PlacementLayerDesc>{ layers.data(), layers.size() };
	input.seed = 4;
	PlacementBakeResult result{ BakePlacementFull(input) };
	const PlacementBakeResult before{ result };
	world.Bump(64.0f, 64.0f, 30.0f, 5.0f); // セクタ (0,0) だけ
	std::vector<uint32_t> dirty{}, expanded{};
	DirtyFromHashes(input, result, dirty);
	ASSERT_EQ(dirty.size(), 1u);
	EXPECT_EQ(dirty[0], 0u);
	ExpandPlacementDirtySectors(4, 4, Span<const uint32_t>{ dirty.data(), dirty.size() }, expanded);
	EXPECT_EQ(expanded.size(), 3u); // (0,0) + B 近傍 (1,0), (0,1)
	BakePlacementSectors(input, Span<const uint32_t>{ expanded.data(), expanded.size() }, result);
	for (uint32_t s = 0; s < result.sectors.size(); ++s)
	{
		if (s == 0 || s == 1 || s == 4) continue;
		ASSERT_EQ(result.sectors[s].instances.size(), before.sectors[s].instances.size()) << s;
		for (size_t i = 0; i < result.sectors[s].instances.size(); ++i)
		{
			EXPECT_EQ(result.sectors[s].instances[i].candidateId, before.sectors[s].instances[i].candidateId);
		}
	}
	// 遠いセクタの個体 ID は変わらない = 局所安定(高さは変わったので (0,0) は変わり得る)
	EXPECT_TRUE(PlacementResultsEqual(result, BakePlacementFull(input)));
}

// 領域焼き(§8「領域焼き」/ §9 L5): 領域外の dirty セクタは焼かない(前回結果のまま)。領域を外せば全体と一致する。
TEST(PlacementIncremental, RegionBakeLeavesDirtySectorsOutsideRegion)
{
	TestWorld world{};
	world.Build(4, 4, [](float, float) { return 30.0f; }, 32);
	std::vector<PlacementLayerDesc> layers{ MakeTreeLayer(1, 3.0f) };
	PlacementBakeInput input{};
	input.worldData = &world.view;
	input.layers = Span<const PlacementLayerDesc>{ layers.data(), layers.size() };
	input.seed = 4;
	PlacementBakeResult result{ BakePlacementFull(input) };
	const PlacementBakeResult before{ result };
	world.Bump(64.0f, 64.0f, 30.0f, 5.0f);   // セクタ (0,0)
	world.Bump(440.0f, 440.0f, 30.0f, 5.0f); // セクタ (3,3)
	PlacementSectorRegion region{};
	region.minX = 0;
	region.minZ = 0;
	region.maxX = 1;
	region.maxZ = 1;
	std::vector<uint32_t> sectors{};
	SelectPlacementBakeSectors(input, result, region, false, sectors);
	EXPECT_NE(std::find(sectors.begin(), sectors.end(), 0u), sectors.end());
	EXPECT_EQ(std::find(sectors.begin(), sectors.end(), 15u), sectors.end()) << "領域外の dirty は焼かない";
	BakePlacementSectors(input, Span<const uint32_t>{ sectors.data(), sectors.size() }, result);
	ASSERT_EQ(result.sectors[15].instances.size(), before.sectors[15].instances.size());
	for (size_t i = 0; i < result.sectors[15].instances.size(); ++i)
	{
		EXPECT_EQ(result.sectors[15].instances[i].candidateId, before.sectors[15].instances[i].candidateId);
		EXPECT_EQ(result.sectors[15].instances[i].y, before.sectors[15].instances[i].y) << "(3,3) は前回の高さのまま";
	}
	EXPECT_EQ(result.sectors[15].inputHash, before.sectors[15].inputHash) << "焼いていないセクタは dirty のまま残る";
	// 領域なし = 残りの dirty を拾って全体焼きと一致。
	SelectPlacementBakeSectors(input, result, PlacementSectorRegion{}, false, sectors);
	EXPECT_NE(std::find(sectors.begin(), sectors.end(), 15u), sectors.end());
	BakePlacementSectors(input, Span<const uint32_t>{ sectors.data(), sectors.size() }, result);
	EXPECT_TRUE(PlacementResultsEqual(result, BakePlacementFull(input)));
}

// 強制領域焼き: 入力が変わっていなくても領域内(+ 相 B の依存)を焼き直す。結果は全体焼きと一致する。
TEST(PlacementIncremental, ForcedRegionBakeRebakesUnchangedSectors)
{
	TestWorld world{};
	world.Build(4, 4, [](float x, float z) { return 30.0f + 0.02f * x + 0.01f * z; }, 32);
	std::vector<PlacementLayerDesc> layers{ MakeTreeLayer(1, 3.0f) };
	PlacementBakeInput input{};
	input.worldData = &world.view;
	input.layers = Span<const PlacementLayerDesc>{ layers.data(), layers.size() };
	input.seed = 9;
	PlacementBakeResult result{ BakePlacementFull(input) };
	PlacementSectorRegion region{};
	region.minX = 2;
	region.minZ = 2;
	region.maxX = 2;
	region.maxZ = 2;
	std::vector<uint32_t> sectors{};
	SelectPlacementBakeSectors(input, result, region, false, sectors);
	EXPECT_TRUE(sectors.empty()) << "変更なし・強制なし = 何も焼かない";
	SelectPlacementBakeSectors(input, result, region, true, sectors);
	const uint32_t centre{ 2u * 4u + 2u };
	EXPECT_NE(std::find(sectors.begin(), sectors.end(), centre), sectors.end());
	std::vector<uint32_t> expected{};
	const uint32_t seed[1]{ centre };
	ExpandPlacementDirtySectors(4, 4, Span<const uint32_t>{ seed, 1 }, expected);
	EXPECT_EQ(sectors.size(), expected.size()) << "相 A の中心 + 依存する相 B 近傍";
	BakePlacementSectors(input, Span<const uint32_t>{ sectors.data(), sectors.size() }, result);
	EXPECT_TRUE(PlacementResultsEqual(result, BakePlacementFull(input)));
}
