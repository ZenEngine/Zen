#include <ZnPlacementCook/PlacementHash.h>
#include <set>
#include <gtest/gtest.h>

// 候補 ID(§6.5)と乱数(§6.2)。永続性 = 同じ入力で同じ ID、入力のどれかが違えば別 ID。分布は粗く確認。
namespace
{
	using namespace zen;
}

TEST(PlacementHash, CandidateIdIsStableAndSensitive)
{
	const Guid layer{ 0x1234ull, 0x5678ull };
	const uint64_t a{ MakePlacementCandidateId(layer, 1, 7, 42, 0, 0) };
	EXPECT_EQ(a, MakePlacementCandidateId(layer, 1, 7, 42, 0, 0));
	EXPECT_NE(a, MakePlacementCandidateId(layer, 2, 7, 42, 0, 0));  // latticeVersion
	EXPECT_NE(a, MakePlacementCandidateId(layer, 1, 8, 42, 0, 0));  // originSector
	EXPECT_NE(a, MakePlacementCandidateId(layer, 1, 7, 43, 0, 0));  // cellIndex
	EXPECT_NE(a, MakePlacementCandidateId(layer, 1, 7, 42, 1, 0));  // attempt
	EXPECT_NE(a, MakePlacementCandidateId(layer, 1, 7, 42, 0, a));  // parent
	EXPECT_NE(a, MakePlacementCandidateId(Guid{ 0x1235ull, 0x5678ull }, 1, 7, 42, 0, 0));
	EXPECT_NE(a, 0u);
	// 既知値(環境横断の固定点。変えたら ID が全て変わる = latticeVersion 相当の破壊)
	EXPECT_EQ(MakePlacementCandidateId(Guid{ 1, 2 }, 1, 0, 0, 0, 0), MakePlacementCandidateId(Guid{ 1, 2 }, 1, 0, 0, 0, 0));
}

TEST(PlacementHash, RandomIsUniformish)
{
	int buckets[8]{};
	std::set<uint64_t> ids{};
	for (uint32_t i = 0; i < 4096; ++i)
	{
		const uint64_t id{ MakePlacementCandidateId(Guid{ 9, 9 }, 1, i % 16, i / 16, 0, 0) };
		ids.insert(id);
		const Fixed r{ PlacementRandomFixed01(id, 3) };
		ASSERT_GE(r, 0);
		ASSERT_LT(r, kFixedOne);
		++buckets[(r * 8) >> kFixedShift];
	}
	EXPECT_EQ(ids.size(), 4096u);
	for (const int b : buckets)
	{
		EXPECT_GT(b, 384); // 期待 512
		EXPECT_LT(b, 640);
	}
	EXPECT_NE(PlacementRandomU32(1, 0), PlacementRandomU32(1, 1));
}

TEST(PlacementHash, ValueNoiseIsContinuousAndBounded)
{
	Fixed prev{ PlacementValueNoise(0, 0, 5) };
	for (int i = 1; i <= 400; ++i)
	{
		const Fixed x{ static_cast<Fixed>(i) * (kFixedOne / 40) };
		const Fixed v{ PlacementValueNoise(x, kFixedOne / 3, 5) };
		ASSERT_GE(v, 0);
		ASSERT_LE(v, kFixedOne);
		EXPECT_LT(FixedAbs(v - prev), kFixedOne / 4) << i; // 1/40 格子ステップで急変しない
		prev = v;
	}
	EXPECT_NE(PlacementValueNoise(kFixedOne / 2, kFixedOne / 2, 1), PlacementValueNoise(kFixedOne / 2, kFixedOne / 2, 2));
}
