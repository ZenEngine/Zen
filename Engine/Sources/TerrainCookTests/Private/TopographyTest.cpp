#include <ZnTerrainCook/TopographyBuild.h>
#include <ZnTerrainCook/OcclusionBuild.h>
#include <ZnCore/Math/MathUtility.h>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <random>
#include <vector>
#include <gtest/gtest.h>

// 地形解析層 Relief / SunExposure の cook 純関数(ProceduralLandscape.md §13.19)。
namespace
{
	using namespace zen;

	std::vector<float> Flat(uint32_t w, uint32_t h, float v = 0.0f) { return std::vector<float>(static_cast<size_t>(w) * h, v); }

	/** 中心 (cx, cz)・半径 r・高さ amp の円錐(amp < 0 で窪地)。 */
	void AddCone(std::vector<float>& hf, uint32_t w, uint32_t h, float cx, float cz, float r, float amp)
	{
		for (uint32_t z = 0; z < h; ++z)
			for (uint32_t x = 0; x < w; ++x)
			{
				const float d{ std::sqrt((static_cast<float>(x) - cx) * (static_cast<float>(x) - cx) + (static_cast<float>(z) - cz) * (static_cast<float>(z) - cz)) };
				if (d < r) hf[static_cast<size_t>(z) * w + x] += amp * (1.0f - d / r);
			}
	}
}

// ---- Relief ----

TEST(Topography, ReliefQuantizationIsCenteredAndSaturates)
{
	EXPECT_EQ(QuantizeTerrainRelief(0.0f, 8.0f), kTerrainReliefZero);
	EXPECT_EQ(QuantizeTerrainRelief(8.0f, 8.0f), 255u);
	EXPECT_EQ(QuantizeTerrainRelief(100.0f, 8.0f), 255u);
	EXPECT_EQ(QuantizeTerrainRelief(-8.0f, 8.0f), 1u);
	EXPECT_EQ(QuantizeTerrainRelief(-100.0f, 8.0f), 1u);
	// 対称(+x と −x は 128 から等距離)。
	EXPECT_EQ(static_cast<int>(QuantizeTerrainRelief(3.0f, 8.0f)) - 128, 128 - static_cast<int>(QuantizeTerrainRelief(-3.0f, 8.0f)));
	EXPECT_NEAR(DequantizeTerrainRelief(QuantizeTerrainRelief(4.0f, 8.0f), 8.0f), 4.0f, 8.0f / 127.0f);
	TerrainReliefParams p{};
	p.radiusMeters = 10.0f;
	EXPECT_EQ(TerrainReliefHaloTexels(2.0f, p), 5u);
}

TEST(Topography, ReliefIsPositiveOnHillsNegativeInPitsZeroOnSlopes)
{
	constexpr uint32_t w{ 80 }, h{ 60 };
	std::vector<float> hf{ Flat(w, h, 10.0f) };
	AddCone(hf, w, h, 20.0f, 30.0f, 12.0f, 6.0f);  // 丘
	AddCone(hf, w, h, 60.0f, 30.0f, 12.0f, -6.0f); // 窪地
	TerrainReliefParams p{};
	p.radiusMeters = 8.0f;
	p.rangeMeters = 4.0f;
	std::vector<uint8_t> out(static_cast<size_t>(w) * h);
	BuildTerrainRelief(hf.data(), w, h, 1.0f, p, out.data());
	EXPECT_GT(out[30 * w + 20], 200u);  // 丘の頂上 = 周りより高い
	EXPECT_LT(out[30 * w + 60], 56u);   // 窪地の底 = 周りより低い
	EXPECT_EQ(out[5 * w + 40], 128u);   // 平地 = 周りと同じ

	// 一様な斜面(坂の向きに無関係に 0 = Slope とは別の情報)。窓が端で欠けない内側だけ見る。
	std::vector<float> ramp(static_cast<size_t>(w) * h);
	for (uint32_t z = 0; z < h; ++z)
		for (uint32_t x = 0; x < w; ++x)
			ramp[static_cast<size_t>(z) * w + x] = 0.5f * static_cast<float>(x) + 0.25f * static_cast<float>(z);
	BuildTerrainRelief(ramp.data(), w, h, 1.0f, p, out.data());
	for (uint32_t z = 10; z < h - 10; ++z)
		for (uint32_t x = 10; x < w - 10; ++x)
			EXPECT_EQ(out[static_cast<size_t>(z) * w + x], 128u) << x << "," << z;
}

TEST(Topography, ReliefUpdateMatchesFullBuild)
{
	constexpr uint32_t w{ 70 }, h{ 50 };
	std::mt19937 rng{ 7 };
	std::uniform_real_distribution<float> u{ 0.0f, 20.0f };
	std::vector<float> hf(static_cast<size_t>(w) * h);
	for (float& v : hf) v = u(rng);
	hf[3 * w + 4] = FLT_MAX; // 穴
	TerrainReliefParams p{};
	p.radiusMeters = 6.0f;
	p.rangeMeters = 5.0f;
	std::vector<uint8_t> current(static_cast<size_t>(w) * h);
	BuildTerrainRelief(hf.data(), w, h, 1.0f, p, current.data());
	// 矩形を書き換えて差分更新 == 全体再計算。
	const TerrainWorldDataRect dirty{ 30, 20, 38, 27 };
	for (uint32_t z = dirty.z0; z < dirty.z1; ++z)
		for (uint32_t x = dirty.x0; x < dirty.x1; ++x)
			hf[static_cast<size_t>(z) * w + x] += 7.0f;
	TerrainReliefIntegral integral{};
	BuildTerrainReliefIntegral(hf.data(), w, h, integral);
	const TerrainWorldDataRect written{ UpdateTerrainRelief(hf.data(), integral, 1.0f, p, dirty, current.data()) };
	EXPECT_EQ(written.x0, 24u);
	EXPECT_EQ(written.x1, 44u);
	std::vector<uint8_t> full(static_cast<size_t>(w) * h);
	BuildTerrainRelief(hf.data(), w, h, 1.0f, p, full.data());
	EXPECT_EQ(current, full);
	EXPECT_EQ(full[3 * w + 4], 128u); // 穴 = 中立
}

// ---- SunExposure ----

TEST(Topography, SunExposureFavorsSlopesFacingTheSun)
{
	constexpr uint32_t w{ 40 }, h{ 40 };
	TerrainSunExposureParams p{};
	p.noonAzimuthRadians = 0.0f;                         // 正午の太陽 = +x 側
	p.noonElevationRadians = Math::DegreesToRadians(45.0f);
	p.scanRangeMeters = 10.0f;
	// 平面: 平均 sin(仰角)(影なし)。
	const std::vector<float> flat{ Flat(w, h) };
	std::vector<uint8_t> out(static_cast<size_t>(w) * h);
	BuildTerrainSunExposure(flat.data(), w, h, 1.0f, p, out.data());
	float expected{ 0.0f };
	for (uint32_t k = 0; k < p.sampleCount; ++k)
	{
		const double t{ -0.5 * Math::Pi + Math::Pi * (static_cast<double>(k) + 0.5) / static_cast<double>(p.sampleCount) };
		expected += std::sin(static_cast<float>(static_cast<double>(p.noonElevationRadians) * std::cos(t)));
	}
	expected /= static_cast<float>(p.sampleCount);
	EXPECT_EQ(out[20 * w + 20], QuantizeTerrainOcclusion(expected));

	// 太陽へ向いた斜面(+x へ下る = 面が +x を向く)> 平面 > 背を向けた斜面。
	std::vector<float> facing(static_cast<size_t>(w) * h), away(static_cast<size_t>(w) * h);
	for (uint32_t z = 0; z < h; ++z)
		for (uint32_t x = 0; x < w; ++x)
		{
			facing[static_cast<size_t>(z) * w + x] = -0.5f * static_cast<float>(x);
			away[static_cast<size_t>(z) * w + x] = 0.5f * static_cast<float>(x);
		}
	std::vector<uint8_t> of(static_cast<size_t>(w) * h), oa(static_cast<size_t>(w) * h);
	BuildTerrainSunExposure(facing.data(), w, h, 1.0f, p, of.data());
	BuildTerrainSunExposure(away.data(), w, h, 1.0f, p, oa.data());
	EXPECT_GT(of[20 * w + 20], out[20 * w + 20]);
	EXPECT_LT(oa[20 * w + 20], out[20 * w + 20]);
}

TEST(Topography, SunExposureIsLowInTheShadowOfAWall)
{
	constexpr uint32_t w{ 50 }, h{ 21 };
	TerrainSunExposureParams p{};
	p.noonAzimuthRadians = 0.0f; // 太陽 = +x 側
	p.noonElevationRadians = Math::DegreesToRadians(30.0f);
	p.scanRangeMeters = 20.0f;
	std::vector<float> hf{ Flat(w, h) };
	for (uint32_t z = 0; z < h; ++z)
		for (uint32_t x = 30; x < w; ++x)
			hf[static_cast<size_t>(z) * w + x] = 40.0f; // +x 側の高い壁
	std::vector<uint8_t> out(static_cast<size_t>(w) * h);
	BuildTerrainSunExposure(hf.data(), w, h, 1.0f, p, out.data());
	const uint32_t zc{ h / 2 };
	EXPECT_LT(out[zc * w + 27], out[zc * w + 5]); // 壁の手前(太陽側が塞がる)は開けた場所より暗い
}

TEST(Topography, SunExposureUpdateMatchesFullBuild)
{
	constexpr uint32_t w{ 48 }, h{ 40 };
	std::mt19937 rng{ 11 };
	std::uniform_real_distribution<float> u{ 0.0f, 12.0f };
	std::vector<float> hf(static_cast<size_t>(w) * h);
	for (float& v : hf) v = u(rng);
	hf[10 * w + 10] = FLT_MAX;
	TerrainSunExposureParams p{};
	p.scanRangeMeters = 6.0f;
	p.sampleCount = 5;
	std::vector<uint8_t> current(static_cast<size_t>(w) * h);
	BuildTerrainSunExposure(hf.data(), w, h, 1.0f, p, current.data());
	const TerrainWorldDataRect dirty{ 20, 15, 26, 19 };
	for (uint32_t z = dirty.z0; z < dirty.z1; ++z)
		for (uint32_t x = dirty.x0; x < dirty.x1; ++x)
			hf[static_cast<size_t>(z) * w + x] += 9.0f;
	(void)UpdateTerrainSunExposure(hf.data(), w, h, 1.0f, p, dirty, current.data());
	std::vector<uint8_t> full(static_cast<size_t>(w) * h);
	BuildTerrainSunExposure(hf.data(), w, h, 1.0f, p, full.data());
	EXPECT_EQ(current, full);
	EXPECT_EQ(full[10 * w + 10], 0u); // 穴 = 0
}
