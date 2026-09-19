#include <ZnTerrainCook/EditLayerCompose.h>
#include <ZnTerrainCook/TerrainBuild.h>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <random>
#include <vector>
#include <gtest/gtest.h>

// 編集レイヤースタックの合成(ProceduralLandscape.md §3.2)。blend 規則・順序依存・可視性・穴・矩形 == 全体。
namespace
{
	using namespace zen;

	constexpr uint32_t kW{ 65 }, kH{ 33 };

	std::vector<float> Plane(float base)
	{
		return std::vector<float>(static_cast<size_t>(kW) * kH, base);
	}

	std::vector<int16_t> CircleDelta(uint32_t cx, uint32_t cz, uint32_t r, int16_t value)
	{
		std::vector<int16_t> d(static_cast<size_t>(kW) * kH, 0);
		for (uint32_t z = 0; z < kH; ++z)
			for (uint32_t x = 0; x < kW; ++x)
			{
				const int64_t dx{ static_cast<int64_t>(x) - cx }, dz{ static_cast<int64_t>(z) - cz };
				if (dx * dx + dz * dz <= static_cast<int64_t>(r) * r) d[z * kW + x] = value;
			}
		return d;
	}
}

TEST(TerrainEditLayer, AdditiveAndSubtractiveBlend)
{
	const std::vector<float> base{ Plane(10.0f) };
	const std::vector<int16_t> bump{ CircleDelta(32, 16, 8, 250) }; // 250 × 1 cm = 2.5 m
	TerrainEditLayerInput raise{};
	raise.heightDelta = bump.data();
	TerrainEditLayerInput lower{};
	lower.heightDelta = bump.data();
	lower.heightAlpha = -0.5f; // 減算(半分)
	const TerrainEditLayerInput layers[]{ raise, lower };
	std::vector<float> out(base.size());
	ComposeTerrainEditLayers(base.data(), nullptr, kW, kH, Span<const TerrainEditLayerInput>{ layers, 2 }, out.data(), nullptr);
	EXPECT_FLOAT_EQ(out[16 * kW + 32], 10.0f + 2.5f - 1.25f); // 円の中心
	EXPECT_FLOAT_EQ(out[0], 10.0f);                            // 円の外
	// 単位を変えると寄与が変わる。
	raise.heightUnit = 0.1f;
	const TerrainEditLayerInput one[]{ raise };
	ComposeTerrainEditLayers(base.data(), nullptr, kW, kH, Span<const TerrainEditLayerInput>{ one, 1 }, out.data(), nullptr);
	EXPECT_FLOAT_EQ(out[16 * kW + 32], 10.0f + 25.0f);
}

TEST(TerrainEditLayer, VisibilityHolesAndInPlace)
{
	std::vector<float> base{ Plane(1.0f) };
	base[5] = FLT_MAX; // 穴
	const std::vector<int16_t> delta(base.size(), 100);
	TerrainEditLayerInput hidden{};
	hidden.heightDelta = delta.data();
	hidden.visible = false;
	TerrainEditLayerInput shown{};
	shown.heightDelta = delta.data();
	const TerrainEditLayerInput layers[]{ hidden, shown };
	// in-place(出力 = 入力配列)。
	ComposeTerrainEditLayers(base.data(), nullptr, kW, kH, Span<const TerrainEditLayerInput>{ layers, 2 }, base.data(), nullptr);
	EXPECT_FLOAT_EQ(base[0], 2.0f);      // 可視層だけ(1 + 100 × 0.01)
	EXPECT_GE(base[5], FLT_MAX);         // 穴は穴のまま
}

TEST(TerrainEditLayer, MaterialIdReplacesByWeightThresholdInOrder)
{
	const std::vector<float> base{ Plane(0.0f) };
	std::vector<uint8_t> baseIds(base.size(), 1);
	std::vector<uint8_t> idA(base.size(), 7), idB(base.size(), 9);
	std::vector<uint8_t> weightA(base.size(), 200), weightB(base.size(), 100);
	weightB[3] = 255;
	TerrainEditLayerInput a{};
	a.materialId = idA.data(); a.materialWeight = weightA.data();
	TerrainEditLayerInput b{};
	b.materialId = idB.data(); b.materialWeight = weightB.data();
	const TerrainEditLayerInput layers[]{ a, b };
	std::vector<uint8_t> out(base.size());
	ComposeTerrainEditLayers(base.data(), baseIds.data(), kW, kH, Span<const TerrainEditLayerInput>{ layers, 2 }, nullptr, out.data());
	EXPECT_EQ(out[0], 7u); // A(200 ≥ 128)が置換、B(100 < 128)は置換しない
	EXPECT_EQ(out[3], 9u); // B の重み 255 のテクセルは後勝ち
	// weightAlpha で B を全体的に弱める → 255 × 0.4 = 102 < 128 → 置換しない。
	b.weightAlpha = 0.4f;
	const TerrainEditLayerInput layers2[]{ a, b };
	ComposeTerrainEditLayers(base.data(), baseIds.data(), kW, kH, Span<const TerrainEditLayerInput>{ layers2, 2 }, nullptr, out.data());
	EXPECT_EQ(out[3], 7u);
	// 重み配列 nullptr = 255 扱い。base nullptr = 0。
	TerrainEditLayerInput c{};
	c.materialId = idB.data();
	const TerrainEditLayerInput layers3[]{ c };
	ComposeTerrainEditLayers(base.data(), nullptr, kW, kH, Span<const TerrainEditLayerInput>{ layers3, 1 }, nullptr, out.data());
	EXPECT_EQ(out[10], 9u);
	ComposeTerrainEditLayers(base.data(), nullptr, kW, kH, Span<const TerrainEditLayerInput>{}, nullptr, out.data());
	EXPECT_EQ(out[10], 0u);
}

TEST(TerrainEditLayer, RectComposeMatchesFullCompose)
{
	std::mt19937 rng{ 99u };
	std::uniform_int_distribution<int32_t> dv{ -3000, 3000 };
	std::uniform_int_distribution<int32_t> du{ 0, 255 };
	std::vector<float> base(static_cast<size_t>(kW) * kH);
	for (size_t i = 0; i < base.size(); ++i) base[i] = std::sin(static_cast<float>(i) * 0.01f) * 20.0f;
	std::vector<int16_t> d0(base.size()), d1(base.size());
	std::vector<uint8_t> id0(base.size()), w0(base.size());
	for (size_t i = 0; i < base.size(); ++i)
	{
		d0[i] = static_cast<int16_t>(dv(rng)); d1[i] = static_cast<int16_t>(dv(rng));
		id0[i] = static_cast<uint8_t>(du(rng)); w0[i] = static_cast<uint8_t>(du(rng));
	}
	TerrainEditLayerInput l0{}; l0.heightDelta = d0.data(); l0.materialId = id0.data(); l0.materialWeight = w0.data(); l0.heightAlpha = 0.7f;
	TerrainEditLayerInput l1{}; l1.heightDelta = d1.data(); l1.heightAlpha = -0.3f; l1.heightUnit = 0.02f;
	const TerrainEditLayerInput layers[]{ l0, l1 };
	std::vector<float> full(base.size()), rect(base.size(), -1.0f);
	std::vector<uint8_t> fullId(base.size()), rectId(base.size(), 250);
	ComposeTerrainEditLayers(base.data(), nullptr, kW, kH, Span<const TerrainEditLayerInput>{ layers, 2 }, full.data(), fullId.data());
	// 矩形をタイル状に分けて合成 → 全体と一致(バイト一致 = 同じ式)。
	for (uint32_t z0 = 0; z0 < kH; z0 += 7)
		for (uint32_t x0 = 0; x0 < kW; x0 += 11)
			ComposeTerrainEditLayersRect(base.data(), nullptr, kW, kH, Span<const TerrainEditLayerInput>{ layers, 2 },
				x0, z0, x0 + 11, z0 + 7, rect.data(), rectId.data());
	EXPECT_EQ(full, rect);
	EXPECT_EQ(fullId, rectId);
	// 量子化後も一致(u16)。
	std::vector<uint16_t> qa{}, qb{};
	float mn{}, mx{};
	QuantizeTerrainHeights(Span<const float>{ full.data(), full.size() }, -100.0f, 200.0f, qa, mn, mx);
	QuantizeTerrainHeights(Span<const float>{ rect.data(), rect.size() }, -100.0f, 200.0f, qb, mn, mx);
	EXPECT_EQ(qa, qb);
}
