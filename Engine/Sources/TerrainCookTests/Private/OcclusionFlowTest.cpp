#include <ZnTerrainCook/OcclusionBuild.h>
#include <ZnTerrainCook/FlowBuild.h>
#include <ZnCore/Math/MathUtility.h> // Math::Pi(正典)
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <random>
#include <vector>
#include <gtest/gtest.h>

// Occlusion / Illumination(有限範囲)と Flow(大域)の cook 純関数(ProceduralLandscape.md §4.1 / §4.3)。
namespace
{
	using namespace zen;

	std::vector<float> Flat(uint32_t w, uint32_t h, float v = 0.0f) { return std::vector<float>(static_cast<size_t>(w) * h, v); }
}

// ---- Occlusion ----

TEST(Occlusion, QuantizationRoundTrip)
{
	EXPECT_EQ(QuantizeTerrainOcclusion(0.0f), 0u);
	EXPECT_EQ(QuantizeTerrainOcclusion(1.0f), 255u);
	EXPECT_EQ(QuantizeTerrainOcclusion(2.0f), 255u);
	EXPECT_EQ(QuantizeTerrainOcclusion(-1.0f), 0u);
	EXPECT_EQ(QuantizeTerrainOcclusion(0.5f), 128u);
	EXPECT_FLOAT_EQ(DequantizeTerrainOcclusion(255u), 1.0f);
	EXPECT_EQ(TerrainOcclusionHaloTexels(2.0f, 32.0f), 16u);
	EXPECT_EQ(TerrainOcclusionHaloTexels(2.0f, 33.0f), 17u);
}

TEST(Occlusion, FlatPlaneIsZero)
{
	constexpr uint32_t w{ 24 }, h{ 20 };
	const std::vector<float> hf{ Flat(w, h, 5.0f) };
	std::vector<uint8_t> out(w * h, 9u);
	TerrainOcclusionParams p{};
	p.scanRangeMeters = 10.0f;
	BuildTerrainOcclusion(hf.data(), w, h, 1.0f, p, out.data());
	for (const uint8_t v : out) EXPECT_EQ(v, 0u);
	// 平面は太陽がどの方位でも全照。
	TerrainIlluminationParams ip{};
	ip.scanRangeMeters = 10.0f;
	ip.sunElevationRadians = 0.3f;
	BuildTerrainIllumination(hf.data(), w, h, 1.0f, ip, out.data());
	for (const uint8_t v : out) EXPECT_EQ(v, 255u);
}

TEST(Occlusion, WallIsHighAndSymmetric)
{
	constexpr uint32_t w{ 40 }, h{ 21 };
	constexpr float spacing{ 1.0f };
	// 壁 = x ≥ 30 が高さ 50。鏡像 = x ≤ 9。
	std::vector<float> east{ Flat(w, h) }, west{ Flat(w, h) };
	for (uint32_t z = 0; z < h; ++z)
		for (uint32_t x = 0; x < w; ++x)
		{
			if (x >= 30) east[z * w + x] = 50.0f;
			if (x <= 9) west[z * w + x] = 50.0f;
		}
	TerrainOcclusionParams p{};
	p.scanRangeMeters = 8.0f;
	p.maxSlopeTan = 1.0f;
	std::vector<uint8_t> oe(w * h), ow(w * h);
	BuildTerrainOcclusion(east.data(), w, h, spacing, p, oe.data());
	BuildTerrainOcclusion(west.data(), w, h, spacing, p, ow.data());
	const uint32_t zc{ h / 2 };
	EXPECT_GT(oe[zc * w + 29], 0u);
	EXPECT_GT(oe[zc * w + 29], oe[zc * w + 22]); // 壁に近いほど高い(7 m 先 = 東 1 方位だけ届く)
	EXPECT_EQ(oe[zc * w + 15], 0u);            // 走査距離の外
	// 壁際: 東 + 北東 + 南東の 3 方位が飽和(1.0)、残り 5 方位は 0 → 3/8。
	EXPECT_EQ(oe[zc * w + 29], QuantizeTerrainOcclusion(3.0f / 8.0f));
	// 鏡像対称。
	for (uint32_t z = 0; z < h; ++z)
		for (uint32_t x = 0; x < w; ++x)
			EXPECT_EQ(oe[z * w + x], ow[z * w + (w - 1 - x)]) << x << "," << z;
	// 穴テクセルは 0、穴は遮蔽しない。
	std::vector<float> holed{ east };
	holed[zc * w + 30] = FLT_MAX;
	std::vector<uint8_t> oh(w * h);
	BuildTerrainOcclusion(holed.data(), w, h, spacing, p, oh.data());
	EXPECT_EQ(oh[zc * w + 30], 0u);
	EXPECT_LE(oh[zc * w + 29], oe[zc * w + 29]);
}

TEST(Occlusion, IlluminationSunBehindWall)
{
	constexpr uint32_t w{ 40 }, h{ 9 };
	std::vector<float> hf{ Flat(w, h) };
	for (uint32_t z = 0; z < h; ++z)
		for (uint32_t x = 30; x < w; ++x) hf[z * w + x] = 50.0f;
	TerrainIlluminationParams ip{};
	ip.scanRangeMeters = 8.0f;
	ip.sunElevationRadians = Math::DegreesToRadians(30.0f);
	std::vector<uint8_t> out(w * h);
	// 太陽が +x(壁側)→ 壁際は影、走査外は照。
	ip.sunAzimuthRadians = 0.0f;
	BuildTerrainIllumination(hf.data(), w, h, 1.0f, ip, out.data());
	EXPECT_EQ(out[4 * w + 29], 0u);
	EXPECT_EQ(out[4 * w + 25], 0u); // 5 m 先に 50 m の壁 → 正接 10 ≫ tan30°
	EXPECT_EQ(out[4 * w + 10], 255u);
	EXPECT_EQ(out[4 * w + 35], 255u); // 壁の上は平ら
	// 太陽が −x → 壁際でも照。
	ip.sunAzimuthRadians = Math::Pi;
	BuildTerrainIllumination(hf.data(), w, h, 1.0f, ip, out.data());
	EXPECT_EQ(out[4 * w + 29], 255u);
	// 軟帯: 水平線正接 == 太陽正接で 0.5。
	std::vector<float> ramp{ Flat(w, h) };
	const float tanS{ std::tan(ip.sunElevationRadians) };
	for (uint32_t z = 0; z < h; ++z)
		for (uint32_t x = 0; x < w; ++x) ramp[z * w + x] = -static_cast<float>(x) * tanS; // +x へ tanS で下る → −x を見ると正接 = tanS
	BuildTerrainIllumination(ramp.data(), w, h, 1.0f, ip, out.data());
	EXPECT_NEAR(static_cast<int>(out[4 * w + 20]), 128, 1);
	// 硬い段差モード。
	ip.softnessTan = 0.0f;
	BuildTerrainIllumination(ramp.data(), w, h, 1.0f, ip, out.data());
	EXPECT_TRUE(out[4 * w + 20] == 0u || out[4 * w + 20] == 255u);
}

TEST(Occlusion, IncrementalUpdateMatchesFullRebuild)
{
	std::mt19937 rng{ 99u };
	const uint32_t sizes[][2]{ { 45, 31 }, { 17, 64 }, { 70, 7 } };
	for (const auto& s : sizes)
	{
		const uint32_t w{ s[0] }, h{ s[1] };
		for (const float scan : { 3.0f, 11.0f, 400.0f }) // ハロ 2/6/200(場より大きい)
		{
			std::vector<float> hf(static_cast<size_t>(w) * h);
			std::uniform_real_distribution<float> hd{ 0.0f, 20.0f };
			for (float& v : hf) v = hd(rng);
			hf[3 * w + 2] = FLT_MAX; // 穴も混ぜる
			TerrainOcclusionParams p{};
			p.scanRangeMeters = scan;
			p.maxSlopeTan = 2.0f;
			TerrainIlluminationParams ip{};
			ip.scanRangeMeters = scan;
			ip.sunAzimuthRadians = 1.1f;
			ip.sunElevationRadians = 0.4f;
			std::vector<uint8_t> occInc(hf.size()), illInc(hf.size());
			BuildTerrainOcclusion(hf.data(), w, h, 2.0f, p, occInc.data());
			BuildTerrainIllumination(hf.data(), w, h, 2.0f, ip, illInc.data());
			std::uniform_int_distribution<uint32_t> dx{ 0, w - 1 }, dz{ 0, h - 1 }, len{ 1, 9 };
			for (int edit = 0; edit < 10; ++edit)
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
						hf[static_cast<size_t>(z) * w + x] = m == 0 ? 60.0f : (m == 1 ? hd(rng) : FLT_MAX);
				EXPECT_FALSE(UpdateTerrainOcclusion(hf.data(), w, h, 2.0f, p, dirty, occInc.data()).Empty());
				EXPECT_FALSE(UpdateTerrainIllumination(hf.data(), w, h, 2.0f, ip, dirty, illInc.data()).Empty());
				std::vector<uint8_t> occFull(hf.size()), illFull(hf.size());
				BuildTerrainOcclusion(hf.data(), w, h, 2.0f, p, occFull.data());
				BuildTerrainIllumination(hf.data(), w, h, 2.0f, ip, illFull.data());
				ASSERT_EQ(occInc, occFull) << w << "x" << h << " scan=" << scan << " edit=" << edit;
				ASSERT_EQ(illInc, illFull) << w << "x" << h << " scan=" << scan << " edit=" << edit;
			}
		}
	}
}

// ---- Flow ----

TEST(Flow, Quantization)
{
	EXPECT_EQ(QuantizeTerrainFlow(1u, 4096u), 0u);
	EXPECT_EQ(QuantizeTerrainFlow(4096u, 4096u), 255u);
	EXPECT_EQ(QuantizeTerrainFlow(64u, 4096u), 128u); // 6/12 × 255 + 0.5 = 128.0
	EXPECT_EQ(QuantizeTerrainFlow(0u, 4096u), 0u);
	EXPECT_EQ(QuantizeTerrainFlow(5u, 1u), 0u);
	EXPECT_EQ(QuantizeTerrainFlow(99999u, 4096u), 255u);
	EXPECT_NEAR(DequantizeTerrainFlow(128u, 4096u), 64.0f, 2.0f); // u8 1 段 ≈ log2 で 0.047 → 約 3 %
}

TEST(Flow, TiltedPlaneAccumulatesDownSlope)
{
	constexpr uint32_t w{ 6 }, h{ 10 };
	std::vector<float> hf(w * h);
	for (uint32_t z = 0; z < h; ++z)
		for (uint32_t x = 0; x < w; ++x) hf[z * w + x] = -static_cast<float>(z); // +z へ下る
	std::vector<uint32_t> down{}, acc{};
	ComputeTerrainFlowDirections(hf.data(), w, h, down);
	ComputeTerrainFlowAccumulation(hf.data(), w, h, acc);
	for (uint32_t z = 0; z < h; ++z)
		for (uint32_t x = 0; x < w; ++x)
		{
			EXPECT_EQ(down[z * w + x], z + 1 < h ? (z + 1) * w + x : kTerrainFlowNoDownstream); // 真下(S)が最急
			EXPECT_EQ(acc[z * w + x], z + 1);
		}
	std::vector<uint8_t> out(w * h);
	BuildTerrainFlow(hf.data(), w, h, out.data());
	for (uint32_t x = 0; x < w; ++x)
	{
		EXPECT_EQ(out[x], 0u);
		for (uint32_t z = 1; z < h; ++z) EXPECT_GE(out[z * w + x], out[(z - 1) * w + x]);
		EXPECT_EQ(out[(h - 1) * w + x], QuantizeTerrainFlow(h, static_cast<uint64_t>(w) * h));
	}
}

TEST(Flow, VValleyFunnelsIntoCentreColumn)
{
	constexpr uint32_t w{ 9 }, h{ 12 };
	constexpr uint32_t cx{ 4 };
	std::vector<float> hf(w * h);
	for (uint32_t z = 0; z < h; ++z)
		for (uint32_t x = 0; x < w; ++x)
			hf[z * w + x] = std::abs(static_cast<float>(x) - static_cast<float>(cx)) - 0.1f * static_cast<float>(z);
	std::vector<uint32_t> acc{};
	ComputeTerrainFlowAccumulation(hf.data(), w, h, acc);
	EXPECT_EQ(acc[(h - 1) * w + cx], w * h); // 全セルが谷底の最下段へ
	for (uint32_t z = 1; z < h; ++z)
	{
		EXPECT_GT(acc[z * w + cx], acc[z * w + cx - 1]);
		EXPECT_GT(acc[z * w + cx], acc[z * w + cx + 1]);
		EXPECT_GT(acc[z * w + cx], acc[(z - 1) * w + cx]);
	}
	// 同率タイブレーク: 平面(全て等高)は下流なし = 累積 1。
	const std::vector<float> flat(w * h, 3.0f);
	ComputeTerrainFlowAccumulation(flat.data(), w, h, acc);
	for (const uint32_t a : acc) EXPECT_EQ(a, 1u);
	// 穴は累積 0、上流にも数えない。
	std::vector<float> holed{ hf };
	holed[(h - 1) * w + cx] = FLT_MAX;
	ComputeTerrainFlowAccumulation(holed.data(), w, h, acc);
	EXPECT_EQ(acc[(h - 1) * w + cx], 0u);
	std::vector<uint8_t> out(w * h);
	BuildTerrainFlow(holed.data(), w, h, out.data());
	EXPECT_EQ(out[(h - 1) * w + cx], 0u);
}

TEST(Flow, DownsampleBoxAverageAndHoles)
{
	constexpr uint32_t w{ 7 }, h{ 5 };
	std::vector<float> hf(w * h);
	for (uint32_t z = 0; z < h; ++z)
		for (uint32_t x = 0; x < w; ++x) hf[z * w + x] = static_cast<float>(x + 10 * z);
	hf[4 * w + 6] = FLT_MAX;
	std::vector<float> out{};
	uint32_t ow{}, oh{};
	DownsampleHeightField(hf.data(), w, h, 2, out, ow, oh);
	ASSERT_EQ(ow, 4u);
	ASSERT_EQ(oh, 3u);
	EXPECT_FLOAT_EQ(out[0], (0.0f + 1.0f + 10.0f + 11.0f) / 4.0f);
	EXPECT_FLOAT_EQ(out[3], (6.0f + 16.0f) / 2.0f);       // 端数ブロック(1 列)
	EXPECT_FLOAT_EQ(out[2 * ow + 0], (40.0f + 41.0f) / 2.0f); // 端数ブロック(1 行)
	EXPECT_GE(out[2 * ow + 3], FLT_MAX);                   // 穴は伝播
	DownsampleHeightField(hf.data(), w, h, 1, out, ow, oh);
	EXPECT_EQ(ow, w);
	EXPECT_EQ(out[5], 5.0f);
}

TEST(Flow, ChangedSectorsByThreshold)
{
	constexpr uint32_t w{ 10 }, h{ 7 }; // 4 テクセルセクタ → 3×2
	std::vector<uint8_t> before(w * h, 100u), after(before);
	after[0] = 103;          // セクタ 0: 差 3
	after[1 * w + 9] = 150;  // セクタ 2: 差 50
	after[6 * w + 5] = 90;   // セクタ 4: 差 10
	std::vector<uint32_t> sectors{};
	FlowChangedSectors(before.data(), after.data(), w, h, 4, 5, sectors);
	EXPECT_EQ(sectors, (std::vector<uint32_t>{ 2u, 4u }));
	FlowChangedSectors(before.data(), after.data(), w, h, 4, 1, sectors);
	EXPECT_EQ(sectors, (std::vector<uint32_t>{ 0u, 2u, 4u }));
	FlowChangedSectors(before.data(), after.data(), w, h, 4, 0, sectors);
	EXPECT_EQ(sectors.size(), 6u);
	FlowChangedSectors(before.data(), before.data(), w, h, 4, 1, sectors);
	EXPECT_TRUE(sectors.empty());
}
