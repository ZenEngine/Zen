#include <ZnTerrainCook/DistanceField.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <random>
#include <vector>
#include <gtest/gtest.h>

// R 打ち切り厳密 EDT(ProceduralLandscape.md §4.1 / §4.3)。
// ゲート: 総当たり厳密距離との一致 / 打ち切り / 符号化の単調性 / 差分更新 == 全体更新(バイト一致)。
namespace
{
	using namespace zen;

	// 総当たり(種子ごとの最短距離)で同じ量子化を通した期待値。
	std::vector<uint8_t> BruteForce(const std::vector<uint8_t>& occ, uint32_t w, uint32_t h, float spacing, float r, TerrainDistanceEncoding enc)
	{
		std::vector<uint8_t> out(occ.size(), 255u);
		std::vector<std::pair<int64_t, int64_t>> seeds{};
		for (uint32_t z = 0; z < h; ++z)
			for (uint32_t x = 0; x < w; ++x)
				if (occ[static_cast<size_t>(z) * w + x] != 0) seeds.emplace_back(x, z);
		for (uint32_t z = 0; z < h; ++z)
		{
			for (uint32_t x = 0; x < w; ++x)
			{
				int64_t best{ -1 };
				for (const auto& [sx, sz] : seeds)
				{
					const int64_t d{ (sx - x) * (sx - x) + (sz - z) * (sz - z) };
					if (best < 0 || d < best) best = d;
				}
				if (best < 0) continue;
				const float d{ std::sqrt(static_cast<float>(best)) * spacing };
				out[static_cast<size_t>(z) * w + x] = QuantizeTerrainDistanceEncoded(d, r, enc);
			}
		}
		return out;
	}
}

TEST(DistanceField, QuantizationEndpointsAndMonotonic)
{
	constexpr float r{ 16.0f };
	EXPECT_EQ(QuantizeTerrainDistance(0.0f, r), 0u);
	EXPECT_EQ(QuantizeTerrainDistance(r, r), 255u);
	EXPECT_EQ(QuantizeTerrainDistance(r * 4.0f, r), 255u);
	EXPECT_EQ(QuantizeTerrainDistance(-1.0f, r), 0u);
	EXPECT_EQ(QuantizeTerrainDistance(8.0f, r), 128u); // 0.5 × 255 + 0.5 = 128.0 → 128
	EXPECT_EQ(QuantizeTerrainDistanceLog(0.0f, r), 0u);
	EXPECT_EQ(QuantizeTerrainDistanceLog(r, r), 255u);
	EXPECT_EQ(QuantizeTerrainDistanceLog(100.0f, r), 255u);
	// 対数は近距離の分解能が高い = 中間では線形より大きい。
	EXPECT_GT(QuantizeTerrainDistanceLog(2.0f, r), QuantizeTerrainDistance(2.0f, r));
	uint8_t prevLin{ 0 }, prevLog{ 0 };
	for (int i = 0; i <= 1000; ++i)
	{
		const float d{ static_cast<float>(i) / 1000.0f * r };
		const uint8_t lin{ QuantizeTerrainDistance(d, r) };
		const uint8_t lg{ QuantizeTerrainDistanceLog(d, r) };
		EXPECT_GE(lin, prevLin);
		EXPECT_GE(lg, prevLog);
		prevLin = lin;
		prevLog = lg;
	}
	// 逆変換はおおむね元に戻る(u8 の段 1 つ分以内)。
	for (uint8_t v : { uint8_t{ 0 }, uint8_t{ 17 }, uint8_t{ 128 }, uint8_t{ 254 }, uint8_t{ 255 } })
	{
		EXPECT_EQ(QuantizeTerrainDistance(DequantizeTerrainDistance(v, r), r), v);
		EXPECT_NEAR(static_cast<int>(QuantizeTerrainDistanceLog(DequantizeTerrainDistanceLog(v, r), r)), static_cast<int>(v), 1);
	}
	// R が無効なら 255。
	EXPECT_EQ(QuantizeTerrainDistance(1.0f, 0.0f), 255u);
	EXPECT_EQ(TerrainDistanceHaloTexels(0.5f, 10.0f), 20u);
	EXPECT_EQ(TerrainDistanceHaloTexels(1.0f, 2.5f), 3u);
}

TEST(DistanceField, SingleSeedExact)
{
	constexpr uint32_t w{ 16 }, h{ 12 };
	std::vector<uint8_t> occ(w * h, 0u);
	occ[7 * w + 5] = 1;
	std::vector<uint8_t> dist(w * h, 0u);
	constexpr float r{ 100.0f };
	BuildTruncatedEdt(occ.data(), w, h, 1.0f, r, dist.data(), TerrainDistanceEncoding::Linear);
	EXPECT_EQ(dist[7 * w + 5], 0u);
	EXPECT_EQ(dist[7 * w + 6], QuantizeTerrainDistance(1.0f, r));
	EXPECT_EQ(dist[11 * w + 8], QuantizeTerrainDistance(5.0f, r)); // 3-4-5
	EXPECT_EQ(dist[0 * w + 0], QuantizeTerrainDistance(std::sqrt(25.0f + 49.0f), r));
	EXPECT_EQ(dist, BruteForce(occ, w, h, 1.0f, r, TerrainDistanceEncoding::Linear));
	// spacing 0.5 でも距離は m 単位。
	BuildTruncatedEdt(occ.data(), w, h, 0.5f, r, dist.data(), TerrainDistanceEncoding::Linear);
	EXPECT_EQ(dist[11 * w + 8], QuantizeTerrainDistance(2.5f, r));
}

TEST(DistanceField, TruncationAndNoSeeds)
{
	constexpr uint32_t w{ 10 }, h{ 4 };
	std::vector<uint8_t> occ(w * h, 0u);
	std::vector<uint8_t> dist(w * h, 7u);
	BuildTruncatedEdt(occ.data(), w, h, 1.0f, 3.0f, dist.data(), TerrainDistanceEncoding::Linear);
	for (const uint8_t v : dist) EXPECT_EQ(v, 255u);
	occ[0] = 1;
	BuildTruncatedEdt(occ.data(), w, h, 1.0f, 3.0f, dist.data(), TerrainDistanceEncoding::Linear);
	EXPECT_EQ(dist[0], 0u);
	EXPECT_EQ(dist[1], QuantizeTerrainDistance(1.0f, 3.0f));
	EXPECT_EQ(dist[2], 170u); // 2/3 × 255 + 0.5 = 170.5 → 170
	EXPECT_EQ(dist[3], 255u);
	EXPECT_EQ(dist[9], 255u);
	EXPECT_EQ(dist[3 * w + 3], 255u);
	// R が spacing 未満(ハロ 1)でも種子 = 0、隣 = 255。
	BuildTruncatedEdt(occ.data(), w, h, 1.0f, 0.75f, dist.data(), TerrainDistanceEncoding::Log);
	EXPECT_EQ(dist[0], 0u);
	EXPECT_EQ(dist[1], 255u);
}

TEST(DistanceField, MatchesBruteForceRandom)
{
	std::mt19937 rng{ 777u };
	const uint32_t sizes[][2]{ { 24, 17 }, { 9, 40 }, { 33, 33 } };
	for (const auto& s : sizes)
	{
		const uint32_t w{ s[0] }, h{ s[1] };
		for (const float r : { 2.0f, 6.5f, 300.0f })
		{
			for (const TerrainDistanceEncoding enc : { TerrainDistanceEncoding::Linear, TerrainDistanceEncoding::Log })
			{
				std::vector<uint8_t> occ(static_cast<size_t>(w) * h, 0u);
				std::uniform_int_distribution<int> coin{ 0, 19 };
				for (uint8_t& v : occ) v = coin(rng) == 0 ? 1u : 0u;
				std::vector<uint8_t> dist(occ.size(), 0u);
				BuildTruncatedEdt(occ.data(), w, h, 0.5f, r, dist.data(), enc);
				EXPECT_EQ(dist, BruteForce(occ, w, h, 0.5f, r, enc)) << w << "x" << h << " R=" << r;
			}
		}
	}
}

TEST(DistanceField, IncrementalUpdateMatchesFullRebuild)
{
	std::mt19937 rng{ 4242u };
	const uint32_t sizes[][2]{ { 64, 48 }, { 37, 53 }, { 128, 9 }, { 5, 70 } };
	for (const auto& s : sizes)
	{
		const uint32_t w{ s[0] }, h{ s[1] };
		for (const float spacing : { 1.0f, 0.5f })
		{
			for (const float r : { 2.5f, 7.0f, 500.0f }) // ハロ = 3/7/500(場より大きい)…非整数境界も含む
			{
				for (const TerrainDistanceEncoding enc : { TerrainDistanceEncoding::Linear, TerrainDistanceEncoding::Log })
				{
					std::vector<uint8_t> occ(static_cast<size_t>(w) * h, 0u);
					std::uniform_int_distribution<int> coin{ 0, 29 };
					for (uint8_t& v : occ) v = coin(rng) == 0 ? 1u : 0u;
					std::vector<uint8_t> incremental(occ.size(), 0u);
					BuildTruncatedEdt(occ.data(), w, h, spacing, r, incremental.data(), enc);
					std::uniform_int_distribution<uint32_t> dx{ 0, w - 1 }, dz{ 0, h - 1 };
					std::uniform_int_distribution<uint32_t> len{ 1, 12 };
					for (int edit = 0; edit < 12; ++edit)
					{
						TerrainWorldDataRect dirty{};
						dirty.x0 = dx(rng);
						dirty.z0 = dz(rng);
						dirty.x1 = (std::min)(dirty.x0 + len(rng), w);
						dirty.z1 = (std::min)(dirty.z0 + len(rng), h);
						std::uniform_int_distribution<int> mode{ 0, 2 };
						const int m{ mode(rng) };
						for (uint32_t z = dirty.z0; z < dirty.z1; ++z)
							for (uint32_t x = dirty.x0; x < dirty.x1; ++x)
							{
								uint8_t& v{ occ[static_cast<size_t>(z) * w + x] };
								v = m == 0 ? 1u : (m == 1 ? 0u : static_cast<uint8_t>(coin(rng) < 10 ? 1u : 0u));
							}
						const TerrainWorldDataRect written{ UpdateTruncatedEdt(occ.data(), w, h, spacing, r, dirty, incremental.data(), enc) };
						EXPECT_FALSE(written.Empty());
						std::vector<uint8_t> full(occ.size(), 0u);
						BuildTruncatedEdt(occ.data(), w, h, spacing, r, full.data(), enc);
						ASSERT_EQ(incremental, full) << w << "x" << h << " spacing=" << spacing << " R=" << r << " edit=" << edit;
					}
				}
			}
		}
	}
}
