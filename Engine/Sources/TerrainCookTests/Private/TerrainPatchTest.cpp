#include <ZnTerrainCook/EditLayerCompose.h>
#include <ZnTerrainCook/TerrainPatch.h>
#include <ZnCore/Math/MathUtility.h>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <random>
#include <vector>
#include <gtest/gtest.h>

// Patches / Splines 層のラスタライズ(ProceduralLandscape.md §3.1/§9 L6)。blend 規則・優先順位・境界・矩形 == 全体。
namespace
{
	using namespace zen;

	constexpr uint32_t kW{ 97 }, kH{ 65 };
	constexpr float kUnit{ 0.01f };

	std::vector<float> Plane(float base)
	{
		return std::vector<float>(static_cast<size_t>(kW) * kH, base);
	}

	struct Raster final
	{
		std::vector<int16_t> delta;
		std::vector<uint8_t> id;
		std::vector<uint8_t> weight;
	};

	Raster Rasterize(const std::vector<float>& base, Span<const TerrainPatchDesc> patches, Span<const TerrainSplineDesc> splines)
	{
		Raster r{ std::vector<int16_t>(base.size()), std::vector<uint8_t>(base.size()), std::vector<uint8_t>(base.size()) };
		RasterizeTerrainPatchLayer(base.data(), kW, kH, patches, splines, kUnit, r.delta.data(), r.id.data(), r.weight.data());
		return r;
	}

	/** ラスタ結果を Paint 層として既存合成器に通した最終高さ。 */
	std::vector<float> Compose(const std::vector<float>& base, const Raster& r)
	{
		TerrainEditLayerInput layer{};
		layer.heightUnit = kUnit;
		layer.heightDelta = r.delta.data();
		layer.materialId = r.id.data();
		layer.materialWeight = r.weight.data();
		const TerrainEditLayerInput layers[]{ layer };
		std::vector<float> out(base.size());
		ComposeTerrainEditLayers(base.data(), nullptr, kW, kH, Span<const TerrainEditLayerInput>{ layers, 1 }, out.data(), nullptr);
		return out;
	}

	size_t Idx(uint32_t x, uint32_t z) { return static_cast<size_t>(z) * kW + x; }

	TerrainPatchDesc Circle(float cx, float cz, float r, TerrainPatchBlend blend, float value, float falloff = 0.5f)
	{
		TerrainPatchDesc p{};
		p.shape = TerrainPatchShape::Circle;
		p.centerX = cx;
		p.centerZ = cz;
		p.halfSizeX = r;
		p.halfSizeZ = r;
		p.falloff = falloff;
		p.blend = blend;
		p.heightValue = value;
		return p;
	}
}

TEST(TerrainPatch, CircleAdditiveRaisesCentreAndFallsOff)
{
	const std::vector<float> base{ Plane(10.0f) };
	const TerrainPatchDesc p[]{ Circle(48.0f, 32.0f, 16.0f, TerrainPatchBlend::Additive, 2.5f) };
	const Raster r{ Rasterize(base, Span<const TerrainPatchDesc>{ p, 1 }, {}) };
	EXPECT_EQ(r.delta[Idx(48, 32)], 250);           // 中心 = 差分そのもの(2.5 m / 1 cm)
	EXPECT_EQ(r.delta[Idx(48 + 8, 32)], 250);       // 内側平坦部(1 − falloff = 半径の半分)
	EXPECT_EQ(r.delta[Idx(48 + 16, 32)], 0);        // 外縁
	EXPECT_EQ(r.delta[Idx(0, 0)], 0);
	// 減衰帯は単調減少。
	int16_t prev{ 250 };
	for (uint32_t x = 56; x <= 64; ++x)
	{
		EXPECT_LE(r.delta[Idx(x, 32)], prev);
		prev = r.delta[Idx(x, 32)];
	}
	EXPECT_GT(r.delta[Idx(60, 32)], 0);
	EXPECT_LT(r.delta[Idx(60, 32)], 250);
	// 既存の合成器を通しても同じ値。
	const std::vector<float> composed{ Compose(base, r) };
	EXPECT_FLOAT_EQ(composed[Idx(48, 32)], 12.5f);
	EXPECT_FLOAT_EQ(composed[Idx(0, 0)], 10.0f);
	// マテリアル無し = ID/重み 0。
	EXPECT_EQ(r.id[Idx(48, 32)], 0);
	EXPECT_EQ(r.weight[Idx(48, 32)], 0);
}

TEST(TerrainPatch, AlphaMinMaxSemantics)
{
	std::vector<float> base{ Plane(10.0f) };
	base[Idx(20, 20)] = 30.0f; // 高い点
	base[Idx(21, 20)] = 1.0f;  // 低い点
	const auto run{ [&](TerrainPatchBlend blend) {
		const TerrainPatchDesc p[]{ Circle(20.5f, 20.0f, 8.0f, blend, 15.0f, 0.0f) }; // 硬い縁・目標 15 m
		return Compose(base, Rasterize(base, Span<const TerrainPatchDesc>{ p, 1 }, {}));
	} };
	const std::vector<float> alpha{ run(TerrainPatchBlend::Alpha) };
	EXPECT_FLOAT_EQ(alpha[Idx(20, 20)], 15.0f);
	EXPECT_FLOAT_EQ(alpha[Idx(21, 20)], 15.0f);
	EXPECT_FLOAT_EQ(alpha[Idx(24, 20)], 15.0f);
	const std::vector<float> mn{ run(TerrainPatchBlend::Min) };
	EXPECT_FLOAT_EQ(mn[Idx(20, 20)], 15.0f); // 30 → 15
	EXPECT_FLOAT_EQ(mn[Idx(21, 20)], 1.0f);  // 1 のまま
	EXPECT_FLOAT_EQ(mn[Idx(24, 20)], 10.0f); // 10 のまま
	const std::vector<float> mx{ run(TerrainPatchBlend::Max) };
	EXPECT_FLOAT_EQ(mx[Idx(20, 20)], 30.0f); // 30 のまま
	EXPECT_FLOAT_EQ(mx[Idx(21, 20)], 15.0f); // 1 → 15
	EXPECT_FLOAT_EQ(mx[Idx(24, 20)], 15.0f); // 10 → 15
	// 穴は穴のまま(差分 0)。
	base[Idx(24, 20)] = FLT_MAX;
	const TerrainPatchDesc p[]{ Circle(20.5f, 20.0f, 8.0f, TerrainPatchBlend::Alpha, 15.0f, 0.0f) };
	const Raster r{ Rasterize(base, Span<const TerrainPatchDesc>{ p, 1 }, {}) };
	EXPECT_EQ(r.delta[Idx(24, 20)], 0);
	EXPECT_EQ(r.delta[Idx(23, 20)], 500);
}

TEST(TerrainPatch, PriorityOrderingAndMaterial)
{
	const std::vector<float> base{ Plane(0.0f) };
	TerrainPatchDesc low{ Circle(40.0f, 30.0f, 12.0f, TerrainPatchBlend::Alpha, 5.0f, 0.0f) };
	low.priority = 10;
	low.materialId = 3;
	TerrainPatchDesc high{ Circle(46.0f, 30.0f, 12.0f, TerrainPatchBlend::Alpha, 9.0f, 0.0f) };
	high.priority = 20;
	high.materialId = 7;
	high.weightScale = 0.4f; // しきい値未満 = ID を置換しない
	// 配列順は逆(high が先)でも priority 昇順で解決 = high が勝つ。
	const TerrainPatchDesc p[]{ high, low };
	const Raster r{ Rasterize(base, Span<const TerrainPatchDesc>{ p, 2 }, {}) };
	EXPECT_EQ(r.delta[Idx(43, 30)], 900); // 重なり = high
	EXPECT_EQ(r.delta[Idx(30, 30)], 500); // low だけ
	EXPECT_EQ(r.delta[Idx(57, 30)], 900); // high だけ
	EXPECT_EQ(r.id[Idx(43, 30)], 3);      // high は weightScale 0.4 で ID を置かない
	EXPECT_EQ(r.weight[Idx(43, 30)], 255);
	EXPECT_EQ(r.id[Idx(57, 30)], 0);
	EXPECT_EQ(r.weight[Idx(57, 30)], 0);
	// 同 priority なら配列順(後勝ち)。
	TerrainPatchDesc a{ low }, b{ high };
	b.priority = 10;
	b.weightScale = 1.0f;
	const TerrainPatchDesc same[]{ b, a };
	const Raster r2{ Rasterize(base, Span<const TerrainPatchDesc>{ same, 2 }, {}) };
	EXPECT_EQ(r2.delta[Idx(43, 30)], 500);
	EXPECT_EQ(r2.id[Idx(43, 30)], 3);
	// Additive は順序無関係。
	TerrainPatchDesc addA{ Circle(40.0f, 30.0f, 12.0f, TerrainPatchBlend::Additive, 1.0f) };
	TerrainPatchDesc addB{ Circle(46.0f, 30.0f, 12.0f, TerrainPatchBlend::Additive, 2.0f) };
	addA.priority = 5;
	addB.priority = 1;
	const TerrainPatchDesc ab[]{ addA, addB };
	const TerrainPatchDesc ba[]{ addB, addA };
	const Raster rab{ Rasterize(base, Span<const TerrainPatchDesc>{ ab, 2 }, {}) };
	const Raster rba{ Rasterize(base, Span<const TerrainPatchDesc>{ ba, 2 }, {}) };
	EXPECT_EQ(rab.delta[Idx(43, 30)], 300);
	EXPECT_EQ(rab.delta, rba.delta);
}

TEST(TerrainPatch, RotatedRoundedRectWeightAndBounds)
{
	TerrainPatchDesc p{};
	p.shape = TerrainPatchShape::RoundedRect;
	p.centerX = 50.0f;
	p.centerZ = 30.0f;
	p.halfSizeX = 20.0f;
	p.halfSizeZ = 5.0f;
	p.cornerRadius = 2.0f;
	p.falloff = 0.0f;
	p.rotationRadians = Math::HalfPi; // 90°: 長軸が Z へ
	// 回転後: X 方向 ±5、Z 方向 ±20。
	EXPECT_FLOAT_EQ(TerrainPatchWeight(p, 50.0f, 30.0f), 1.0f);
	EXPECT_FLOAT_EQ(TerrainPatchWeight(p, 50.0f, 30.0f + 18.0f), 1.0f);
	EXPECT_FLOAT_EQ(TerrainPatchWeight(p, 50.0f + 4.0f, 30.0f), 1.0f);
	EXPECT_FLOAT_EQ(TerrainPatchWeight(p, 50.0f + 18.0f, 30.0f), 0.0f); // 回転前なら内側だった位置
	EXPECT_FLOAT_EQ(TerrainPatchWeight(p, 50.0f, 30.0f + 21.0f), 0.0f);
	// 角は丸い: 角の頂点は外、角丸の内側は中。
	EXPECT_FLOAT_EQ(TerrainPatchWeight(p, 55.0f - 0.01f, 50.0f - 0.01f), 0.0f);
	EXPECT_FLOAT_EQ(TerrainPatchWeight(p, 53.0f, 48.0f), 1.0f);
	// 境界は回転を含み保守的、かつ全ての非零重みを含む。
	const TerrainWorldDataRect b{ TerrainPatchBounds(p, kW, kH) };
	EXPECT_LE(b.x0, 45u);
	EXPECT_GE(b.x1, 56u);
	EXPECT_LE(b.z0, 10u);
	EXPECT_GE(b.z1, 51u);
	EXPECT_LT(b.x1 - b.x0, 20u); // 回転前の X 幅(40)ではなく回転後の幅
	for (uint32_t z = 0; z < kH; ++z)
		for (uint32_t x = 0; x < kW; ++x)
		{
			if (TerrainPatchWeight(p, static_cast<float>(x), static_cast<float>(z)) > 0.0f)
			{
				EXPECT_TRUE(x >= b.x0 && x < b.x1 && z >= b.z0 && z < b.z1) << x << "," << z;
			}
		}
	// 減衰帯つきの角丸矩形は縁で 0 へ落ちる。
	p.falloff = 0.5f;
	EXPECT_FLOAT_EQ(TerrainPatchWeight(p, 50.0f, 30.0f), 1.0f);
	const float edge{ TerrainPatchWeight(p, 54.0f, 30.0f) };
	EXPECT_GT(edge, 0.0f);
	EXPECT_LT(edge, 1.0f);
}

TEST(TerrainPatch, SourceHeightsAreSampledBilinearly)
{
	const std::vector<float> base{ Plane(0.0f) };
	const float src[]{ 0.0f, 4.0f, 0.0f, 4.0f }; // 2×2: 左 0、右 4
	TerrainPatchDesc p{ Circle(40.0f, 30.0f, 10.0f, TerrainPatchBlend::Additive, 1.0f, 0.0f) };
	p.sourceHeights = src;
	p.sourceW = 2;
	p.sourceH = 2;
	const Raster r{ Rasterize(base, Span<const TerrainPatchDesc>{ &p, 1 }, {}) };
	EXPECT_EQ(r.delta[Idx(40, 30)], 300); // 中央 = 1 + 2
	EXPECT_EQ(r.delta[Idx(31, 30)], 100); // 左端 = 1 + 0
	EXPECT_EQ(r.delta[Idx(49, 30)], 500); // 右端 = 1 + 4
}

TEST(TerrainPatch, StraightRoadFlattensCorridorAndMask)
{
	// 斜面 h = 0.25 × x
	std::vector<float> base(static_cast<size_t>(kW) * kH);
	for (uint32_t z = 0; z < kH; ++z)
		for (uint32_t x = 0; x < kW; ++x) base[Idx(x, z)] = 0.25f * static_cast<float>(x);
	const TerrainSplinePoint pts[]{
		{ 10.0f, 32.0f, 3.0f, 5.0f, 4.0f, -1.0f },
		{ 80.0f, 32.0f, 3.0f, 5.0f, 4.0f, -1.0f },
	};
	TerrainSplineDesc road{};
	road.points = Span<const TerrainSplinePoint>{ pts, 2 };
	road.blend = TerrainPatchBlend::Alpha;
	road.materialId = 9;
	const Raster r{ Rasterize(base, {}, Span<const TerrainSplineDesc>{ &road, 1 }) };
	const std::vector<float> composed{ Compose(base, r) };
	for (uint32_t x = 10; x <= 80; ++x)
	{
		for (uint32_t z = 29; z <= 35; ++z)
		{
			EXPECT_NEAR(composed[Idx(x, z)], 5.0f, 0.006f) << x << "," << z; // 幅内は 5 m(量子化 1 cm)
			EXPECT_EQ(r.id[Idx(x, z)], 9);
			EXPECT_EQ(r.weight[Idx(x, z)], 255);
		}
		EXPECT_FLOAT_EQ(composed[Idx(x, 40)], base[Idx(x, 40)]); // 法肩の外 = 元のまま
		EXPECT_EQ(r.id[Idx(x, 40)], 0);
	}
	// 法肩は幅内から外へ向けて元の高さへ戻る(x=60: 元 15 m、道 5 m)。
	EXPECT_GT(composed[Idx(60, 36)], 5.0f);
	EXPECT_LT(composed[Idx(60, 36)], 15.0f);
	EXPECT_LT(composed[Idx(60, 36)], composed[Idx(60, 38)]);
	// マスクは halfWidth 以内だけ 1。
	std::vector<uint8_t> mask(base.size());
	RasterizeSplineMask(kW, kH, Span<const TerrainSplineDesc>{ &road, 1 }, mask.data());
	EXPECT_EQ(mask[Idx(40, 32)], 1);
	EXPECT_EQ(mask[Idx(40, 35)], 1);
	EXPECT_EQ(mask[Idx(40, 36)], 0);
	EXPECT_EQ(mask[Idx(9, 32)], 1);  // 端点の丸い先端(距離 1 ≤ 3)
	EXPECT_EQ(mask[Idx(6, 32)], 0);
	EXPECT_EQ(mask[Idx(40, 0)], 0);
	// 境界は道全体を覆う。
	const TerrainWorldDataRect b{ TerrainSplineBounds(road, kW, kH) };
	EXPECT_LE(b.x0, 3u);
	EXPECT_GE(b.x1, 88u);
	EXPECT_LE(b.z0, 25u);
	EXPECT_GE(b.z1, 40u);
}

TEST(TerrainPatch, RectMatchesFullByteForByte)
{
	std::mt19937 rng{ 20260915u };
	std::uniform_real_distribution<float> ux{ -5.0f, static_cast<float>(kW) + 5.0f };
	std::uniform_real_distribution<float> uz{ -5.0f, static_cast<float>(kH) + 5.0f };
	std::uniform_real_distribution<float> unit{ 0.0f, 1.0f };
	std::uniform_int_distribution<int> blend{ 0, 3 };
	std::uniform_int_distribution<int> prio{ -3, 3 };
	std::vector<float> base(static_cast<size_t>(kW) * kH);
	for (float& h : base) h = unit(rng) * 20.0f;
	base[Idx(50, 20)] = FLT_MAX;
	std::vector<TerrainPatchDesc> patches{};
	for (int i = 0; i < 24; ++i)
	{
		TerrainPatchDesc p{};
		p.shape = (i & 1) ? TerrainPatchShape::RoundedRect : TerrainPatchShape::Circle;
		p.centerX = ux(rng);
		p.centerZ = uz(rng);
		p.halfSizeX = 2.0f + unit(rng) * 14.0f;
		p.halfSizeZ = 2.0f + unit(rng) * 14.0f;
		p.rotationRadians = unit(rng) * Math::TwoPi;
		p.cornerRadius = unit(rng) * 2.0f;
		p.falloff = unit(rng);
		p.blend = static_cast<TerrainPatchBlend>(blend(rng));
		p.priority = prio(rng);
		p.heightValue = unit(rng) * 30.0f - 10.0f;
		p.materialId = (i % 3 == 0) ? kTerrainPatchNoMaterial : static_cast<uint8_t>(i);
		p.weightScale = 0.3f + unit(rng) * 0.7f;
		patches.push_back(p);
	}
	std::vector<std::vector<TerrainSplinePoint>> points(4);
	std::vector<TerrainSplineDesc> splines{};
	for (size_t s = 0; s < points.size(); ++s)
	{
		for (int i = 0; i < 4; ++i)
		{
			points[s].push_back({ ux(rng), uz(rng), 1.0f + unit(rng) * 3.0f, unit(rng) * 10.0f, unit(rng) * 5.0f, unit(rng) * 2.0f - 1.0f });
		}
		TerrainSplineDesc d{};
		d.points = Span<const TerrainSplinePoint>{ points[s].data(), points[s].size() };
		d.closed = (s & 1) != 0;
		d.blend = static_cast<TerrainPatchBlend>(blend(rng));
		d.priority = prio(rng);
		d.materialId = static_cast<uint8_t>(100 + s);
		splines.push_back(d);
	}
	const Span<const TerrainPatchDesc> ps{ patches.data(), patches.size() };
	const Span<const TerrainSplineDesc> ss{ splines.data(), splines.size() };
	const Raster full{ Rasterize(base, ps, ss) };
	EXPECT_EQ(full.delta[Idx(50, 20)], 0); // 穴
	std::uniform_int_distribution<uint32_t> rx{ 0, kW }, rz{ 0, kH };
	for (int trial = 0; trial < 16; ++trial)
	{
		uint32_t x0{ rx(rng) }, x1{ rx(rng) }, z0{ rz(rng) }, z1{ rz(rng) };
		if (x0 > x1) std::swap(x0, x1);
		if (z0 > z1) std::swap(z0, z1);
		Raster part{ std::vector<int16_t>(base.size(), int16_t{ -1 }), std::vector<uint8_t>(base.size(), uint8_t{ 200 }), std::vector<uint8_t>(base.size(), uint8_t{ 200 }) };
		RasterizeTerrainPatchLayerRect(base.data(), kW, kH, ps, ss, kUnit, x0, z0, x1, z1, part.delta.data(), part.id.data(), part.weight.data());
		for (uint32_t z = 0; z < kH; ++z)
			for (uint32_t x = 0; x < kW; ++x)
			{
				const bool inside{ x >= x0 && x < x1 && z >= z0 && z < z1 };
				const size_t i{ Idx(x, z) };
				if (inside)
				{
					ASSERT_EQ(part.delta[i], full.delta[i]) << trial << ":" << x << "," << z;
					ASSERT_EQ(part.id[i], full.id[i]) << trial << ":" << x << "," << z;
					ASSERT_EQ(part.weight[i], full.weight[i]) << trial << ":" << x << "," << z;
				}
				else
				{
					ASSERT_EQ(part.delta[i], -1);
					ASSERT_EQ(part.id[i], 200);
				}
			}
	}
}
