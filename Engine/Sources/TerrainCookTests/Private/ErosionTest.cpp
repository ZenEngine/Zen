#include <ZnTerrainCook/Erosion.h>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <vector>
#include <gtest/gtest.h>

// Procedural 層 = 侵食の CPU 参照(ProceduralLandscape.md §9 L7)。質量保存・決定性・穴・熱侵食の安息角。
namespace
{
	using namespace zen;

	constexpr uint32_t kW{ 64 }, kH{ 64 };
	constexpr float kSpacing{ 1.0f };

	size_t Idx(uint32_t x, uint32_t z) { return static_cast<size_t>(z) * kW + x; }

	/** 中央が高い円錐(頂点 20 m、半径 30 で 0)。 */
	std::vector<float> Cone()
	{
		std::vector<float> h(static_cast<size_t>(kW) * kH);
		for (uint32_t z = 0; z < kH; ++z)
			for (uint32_t x = 0; x < kW; ++x)
			{
				const float dx{ static_cast<float>(x) - 31.5f }, dz{ static_cast<float>(z) - 31.5f };
				const float d{ std::sqrt(dx * dx + dz * dz) };
				h[Idx(x, z)] = (std::max)(20.0f - d * (20.0f / 30.0f), 0.0f);
			}
		return h;
	}

	double Sum(const std::vector<float>& h)
	{
		double s{ 0.0 };
		for (const float v : h)
		{
			if (v < FLT_MAX) s += static_cast<double>(v);
		}
		return s;
	}

	TerrainErosionParams Hydraulic(uint32_t seed, uint32_t droplets)
	{
		TerrainErosionParams p{};
		p.seed = seed;
		p.dropletCount = droplets;
		p.thermalIterations = 0;
		return p;
	}
}

TEST(Erosion, ConeGetsGulliesAndConservesMass)
{
	const std::vector<float> before{ Cone() };
	std::vector<float> after(before.size());
	std::vector<uint8_t> wear(before.size()), deposition(before.size());
	SimulateTerrainErosion(before.data(), kW, kH, kSpacing, Hydraulic(7, 4000), after.data(), wear.data(), deposition.data());
	const float maxChange{ ErosionChangeMetric(before.data(), after.data(), before.size()) };
	EXPECT_GT(maxChange, 0.01f);
	// 質量(Σ高さ)は float 丸め誤差の範囲で保存(液滴の死亡時に残土を置く)。
	const double sumBefore{ Sum(before) }, sumAfter{ Sum(after) };
	EXPECT_NEAR(sumAfter, sumBefore, sumBefore * 1e-4);
	// Wear/Deposition は最大変化で正規化された u8。最大変化の場所はどちらかが 255。
	uint8_t maxWear{ 0 }, maxDep{ 0 };
	for (size_t i = 0; i < before.size(); ++i)
	{
		maxWear = (std::max)(maxWear, wear[i]);
		maxDep = (std::max)(maxDep, deposition[i]);
		EXPECT_FALSE(wear[i] > 0 && deposition[i] > 0) << i; // 同じテクセルで両方は立たない
	}
	EXPECT_EQ((std::max)(maxWear, maxDep), 255);
	EXPECT_GT(maxWear, 0);
	EXPECT_GT(maxDep, 0);
	// 層差分(1 cm 単位)へ落とせる。最大の |差分| は maxChange と整合。
	std::vector<int16_t> delta(before.size());
	ErosionToLayerDelta(before.data(), after.data(), before.size(), 0.01f, delta.data());
	int32_t maxAbs{ 0 };
	for (const int16_t d : delta) maxAbs = (std::max)(maxAbs, std::abs(static_cast<int32_t>(d)));
	EXPECT_NEAR(static_cast<float>(maxAbs), maxChange * 100.0f, 1.0f);
	// 平面には侵食が起きない(勾配 0 = 容量最小・すぐ堆積で戻る = 純変化 ≈ 0)。
	const std::vector<float> flat(before.size(), 3.0f);
	std::vector<float> flatAfter(flat.size());
	SimulateTerrainErosion(flat.data(), kW, kH, kSpacing, Hydraulic(3, 500), flatAfter.data(), nullptr, nullptr);
	EXPECT_LT(ErosionChangeMetric(flat.data(), flatAfter.data(), flat.size()), 0.05f);
}

TEST(Erosion, DeterministicPerSeed)
{
	const std::vector<float> before{ Cone() };
	std::vector<float> a(before.size()), b(before.size()), c(before.size());
	TerrainErosionParams p{ Hydraulic(11, 1500) };
	p.thermalIterations = 4;
	SimulateTerrainErosion(before.data(), kW, kH, kSpacing, p, a.data(), nullptr, nullptr);
	SimulateTerrainErosion(before.data(), kW, kH, kSpacing, p, b.data(), nullptr, nullptr);
	EXPECT_EQ(a, b); // 同 seed = バイト一致
	p.seed = 12;
	SimulateTerrainErosion(before.data(), kW, kH, kSpacing, p, c.data(), nullptr, nullptr);
	EXPECT_NE(a, c); // 別 seed = 別の谷
	// in-place も同じ結果。
	std::vector<float> inPlace{ before };
	p.seed = 11;
	SimulateTerrainErosion(inPlace.data(), kW, kH, kSpacing, p, inPlace.data(), nullptr, nullptr);
	EXPECT_EQ(inPlace, a);
}

TEST(Erosion, HolesAreUntouchedAndImpassable)
{
	std::vector<float> before{ Cone() };
	// 頂点の脇に穴の帯(液滴が踏み込めない)。
	for (uint32_t z = 20; z < 44; ++z) before[Idx(36, z)] = FLT_MAX;
	before[Idx(5, 5)] = FLT_MAX;
	std::vector<float> after(before.size());
	std::vector<uint8_t> wear(before.size());
	TerrainErosionParams p{ Hydraulic(5, 3000) };
	p.thermalIterations = 3;
	SimulateTerrainErosion(before.data(), kW, kH, kSpacing, p, after.data(), wear.data(), nullptr);
	for (size_t i = 0; i < before.size(); ++i)
	{
		if (before[i] >= FLT_MAX)
		{
			EXPECT_GE(after[i], FLT_MAX) << i;
			EXPECT_EQ(wear[i], 0) << i;
		}
		else
		{
			EXPECT_LT(after[i], FLT_MAX) << i;
		}
	}
	EXPECT_GT(ErosionChangeMetric(before.data(), after.data(), before.size()), 0.0f);
	EXPECT_NEAR(Sum(after), Sum(before), Sum(before) * 1e-4);
	std::vector<int16_t> delta(before.size());
	ErosionToLayerDelta(before.data(), after.data(), before.size(), 0.01f, delta.data());
	EXPECT_EQ(delta[Idx(36, 30)], 0);
}

TEST(Erosion, ThermalAloneFlattensCliffBelowTalus)
{
	// 左半分 10 m / 右半分 0 m の崖(spacing 1・安息 tan 0.7 = 隣接差 ≤ 0.7 m へ落ち着く)。
	std::vector<float> before(static_cast<size_t>(kW) * kH);
	for (uint32_t z = 0; z < kH; ++z)
		for (uint32_t x = 0; x < kW; ++x) before[Idx(x, z)] = x < 32 ? 10.0f : 0.0f;
	TerrainErosionParams p{};
	p.dropletCount = 0;
	p.thermalTalusTan = 0.7f;
	p.thermalRate = 0.5f;
	p.thermalIterations = 400;
	std::vector<float> after(before.size());
	SimulateTerrainErosion(before.data(), kW, kH, kSpacing, p, after.data(), nullptr, nullptr);
	float maxStep{ 0.0f };
	for (uint32_t z = 0; z < kH; ++z)
		for (uint32_t x = 0; x + 1 < kW; ++x)
		{
			maxStep = (std::max)(maxStep, std::abs(after[Idx(x + 1, z)] - after[Idx(x, z)]));
		}
	EXPECT_LE(maxStep, 0.7f * 1.05f);
	EXPECT_GT(maxStep, 0.1f);                                   // 平坦にはならない(安息角の斜面)
	EXPECT_NEAR(Sum(after), Sum(before), Sum(before) * 1e-5);   // 質量保存
	EXPECT_LT(after[Idx(31, 32)], 10.0f);                       // 崖上が崩れる
	EXPECT_GT(after[Idx(32, 32)], 0.0f);                        // 崖下に積もる
	// 熱だけでは Σ が変わらないので差分の合計も ≈ 0。
	std::vector<int16_t> delta(before.size());
	ErosionToLayerDelta(before.data(), after.data(), before.size(), 0.01f, delta.data());
	int64_t total{ 0 };
	for (const int16_t d : delta) total += d;
	EXPECT_LT(std::abs(total), static_cast<int64_t>(before.size()));
}
