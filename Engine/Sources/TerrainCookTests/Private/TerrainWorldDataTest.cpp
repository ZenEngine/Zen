#include <ZnTerrainCook/TerrainBuild.h>
#include <ZnTerrainCook/WorldDataBuild.h>
#include <ZnCore/Math/MathUtility.h> // Math::Pi / RadiansToDegrees(正典)
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>
#include <gtest/gtest.h>

// WorldData 派生層(Slope/Curvature)の cook 純関数(ProceduralLandscape.md §4 L0)。
// ゲート: 解析値一致 / セクタ境界一致 / 差分更新 == 全体更新(バイト一致)。
namespace
{
	using namespace zen;

	constexpr float kSpacing{ kTerrainSampleSpacingMeters };

	// 2×2 セクタ(513×513)の合成高さ場(TerrainBuildTest と同型)。
	std::vector<float> MakeField(uint32_t w, uint32_t h)
	{
		std::vector<float> f(static_cast<size_t>(w) * h);
		for (uint32_t z = 0; z < h; ++z)
			for (uint32_t x = 0; x < w; ++x)
				f[z * w + x] = 3.0f * std::sin(x * 0.05f) + 2.0f * std::cos(z * 0.03f) + x * 0.001f;
		return f;
	}

	// 解析ハイトマップ(E:\analytic_heightmaps。無ければ skip)。
	constexpr uint32_t kW{ 513 };
	constexpr float kHeightScale{ 100.0f };
	const char* const kDataDir{ "E:/analytic_heightmaps" };

	bool LoadR16Field(const char* name, std::vector<float>& out)
	{
		const std::string base{ std::string{ kDataDir } + "/" + name + "_513.r16" };
		std::ifstream r16{ base, std::ios::binary };
		if (!r16) return false;
		std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(r16)), std::istreambuf_iterator<char>());
		if (bytes.size() != static_cast<size_t>(kW) * kW * 2) return false;
		uint32_t w{}, h{};
		std::vector<float> normalized{};
		if (!DecodeTerrainHeightSource(Span<const std::byte>{ reinterpret_cast<const std::byte*>(bytes.data()), bytes.size() },
			TerrainSourceFormat::R16, kW, kW, w, h, normalized)) return false;
		out.resize(normalized.size());
		for (size_t i = 0; i < out.size(); ++i) out[i] = normalized[i] * kHeightScale;
		return true;
	}
	bool HasData() { return std::filesystem::exists(std::string{ kDataDir } + "/saddle_513.r16"); }
}

TEST(TerrainWorldData, QuantizationRoundTrip)
{
	EXPECT_EQ(QuantizeTerrainSlope(0.0f), 0u);
	EXPECT_EQ(QuantizeTerrainSlope(90.0f), 255u);
	EXPECT_EQ(QuantizeTerrainSlope(120.0f), 255u);
	EXPECT_NEAR(DequantizeTerrainSlope(QuantizeTerrainSlope(30.0f)), 30.0f, 90.0f / 255.0f * 0.5f + 1e-4f);
	EXPECT_EQ(QuantizeTerrainCurvature(0.0f), kTerrainCurvatureZero);
	EXPECT_EQ(QuantizeTerrainCurvature(kTerrainCurvatureRange), 255u);
	EXPECT_EQ(QuantizeTerrainCurvature(-kTerrainCurvatureRange), 1u);
	EXPECT_EQ(QuantizeTerrainCurvature(-10.0f), 1u);
	EXPECT_NEAR(DequantizeTerrainCurvature(QuantizeTerrainCurvature(0.25f)), 0.25f, kTerrainCurvatureRange / 127.0f * 0.5f + 1e-4f);
}

TEST(TerrainWorldData, PlaneAndParaboloidMatchAnalytic)
{
	// 平面 h = a x + b z(x,z は m): 傾斜 = atan(sqrt(a²+b²))、曲率 0(境界含む = 片側差分でも一致)。
	{
		const uint32_t w{ 65 }, h{ 65 };
		const float a{ 0.25f }, b{ -0.5f };
		std::vector<float> f(static_cast<size_t>(w) * h);
		for (uint32_t z = 0; z < h; ++z)
			for (uint32_t x = 0; x < w; ++x)
				f[z * w + x] = a * x * kSpacing + b * z * kSpacing + 7.0f;
		const float expectDeg{ Math::RadiansToDegrees(std::atan(std::sqrt(a * a + b * b))) };
		for (uint32_t z = 0; z < h; ++z)
		{
			for (uint32_t x = 0; x < w; ++x)
			{
				ASSERT_NEAR(ComputeTerrainSlopeDegrees(f.data(), w, h, kSpacing, x, z), expectDeg, 1e-3f) << x << "," << z;
				ASSERT_NEAR(ComputeTerrainCurvature(f.data(), w, h, kSpacing, x, z), 0.0f, 1e-4f) << x << "," << z;
			}
		}
	}
	// 放物面 h = k (x² + z²)(m): 内部の曲率 = (2k s² + 2k s²) / s = 4 k s(s = spacing)。
	{
		const uint32_t w{ 65 }, h{ 65 };
		const float k{ 0.125f };
		std::vector<float> f(static_cast<size_t>(w) * h);
		for (uint32_t z = 0; z < h; ++z)
			for (uint32_t x = 0; x < w; ++x)
			{
				const float X{ (static_cast<float>(x) - 32.0f) * kSpacing }, Z{ (static_cast<float>(z) - 32.0f) * kSpacing };
				f[z * w + x] = k * (X * X + Z * Z);
			}
		const float expectCurv{ 4.0f * k * kSpacing };
		for (uint32_t z = 1; z + 1 < h; ++z)
		{
			for (uint32_t x = 1; x + 1 < w; ++x)
			{
				ASSERT_NEAR(ComputeTerrainCurvature(f.data(), w, h, kSpacing, x, z), expectCurv, 1e-4f) << x << "," << z;
				const float X{ (static_cast<float>(x) - 32.0f) * kSpacing }, Z{ (static_cast<float>(z) - 32.0f) * kSpacing };
				const float grad{ 2.0f * k * std::sqrt(X * X + Z * Z) }; // 中央差分は 2 次多項式で厳密
				ASSERT_NEAR(ComputeTerrainSlopeDegrees(f.data(), w, h, kSpacing, x, z), Math::RadiansToDegrees(std::atan(grad)), 1e-3f);
			}
		}
		// 鞍 h = k (x² − z²): 曲率 0。
		for (uint32_t z = 0; z < h; ++z)
			for (uint32_t x = 0; x < w; ++x)
			{
				const float X{ (static_cast<float>(x) - 32.0f) * kSpacing }, Z{ (static_cast<float>(z) - 32.0f) * kSpacing };
				f[z * w + x] = k * (X * X - Z * Z);
			}
		for (uint32_t z = 1; z + 1 < h; ++z)
			for (uint32_t x = 1; x + 1 < w; ++x)
				ASSERT_NEAR(ComputeTerrainCurvature(f.data(), w, h, kSpacing, x, z), 0.0f, 1e-4f);
	}
}

TEST(TerrainWorldData, HolesYieldZero)
{
	const uint32_t w{ 5 }, h{ 5 };
	std::vector<float> f(25, 1.0f);
	f[2 * 5 + 2] = FLT_MAX;
	EXPECT_FLOAT_EQ(ComputeTerrainSlopeDegrees(f.data(), w, h, kSpacing, 2, 1), 0.0f); // 隣が穴
	EXPECT_FLOAT_EQ(ComputeTerrainCurvature(f.data(), w, h, kSpacing, 2, 2), 0.0f);    // 自分が穴
	EXPECT_EQ(QuantizeTerrainCurvature(ComputeTerrainCurvature(f.data(), w, h, kSpacing, 2, 2)), kTerrainCurvatureZero);
}

TEST(TerrainWorldData, SectorBoundaryMatchesAfterSliceAndDownsample)
{
	const uint32_t w{ 513 }, h{ 513 };
	const std::vector<float> field{ MakeField(w, h) };
	std::vector<uint8_t> slope(field.size()), curv(field.size());
	BuildTerrainWorldDataField(field.data(), w, h, kSpacing, slope.data(), curv.data());
	const TerrainNodeBuild nodes{ BuildTerrainNodes(field.data(), w, h, nullptr, 2, 2, 3) };
	const TerrainWorldDataNodeBuild wd{ BuildTerrainWorldDataNodes(nodes, 2, 2, 3, slope.data(), curv.data(), w, h) };
	ASSERT_EQ(wd.layers[0].size(), nodes.nodes.size());
	// 全ノードが 257² を持つ。
	for (size_t n = 0; n < nodes.nodes.size(); ++n)
	{
		ASSERT_EQ(wd.layers[0][n].size(), 257u * 257u) << n;
		ASSERT_EQ(wd.layers[1][n].size(), 257u * 257u) << n;
	}
	// LOD0: 隣接セクタの共有辺(列 256 / 列 0)が一致。record は粗→細(LOD2:1, LOD1:1, LOD0:4)。
	const auto lod0{ [&](uint32_t gx, uint32_t gz) -> size_t {
		for (size_t n = 0; n < nodes.nodes.size(); ++n)
			if (nodes.nodes[n].lod == 0 && nodes.nodes[n].gridX == static_cast<int32_t>(gx) && nodes.nodes[n].gridZ == static_cast<int32_t>(gz)) return n;
		return SIZE_MAX;
	} };
	const size_t n00{ lod0(0, 0) }, n10{ lod0(1, 0) }, n01{ lod0(0, 1) };
	ASSERT_NE(n00, SIZE_MAX); ASSERT_NE(n10, SIZE_MAX); ASSERT_NE(n01, SIZE_MAX);
	for (uint32_t layer = 0; layer < kTerrainWorldDataHeightDerivedLayerCount; ++layer)
	{
		for (uint32_t j = 0; j < 257; ++j)
		{
			ASSERT_EQ(wd.layers[layer][n00][j * 257 + 256], wd.layers[layer][n10][j * 257 + 0]) << "layer " << layer << " row " << j;
			ASSERT_EQ(wd.layers[layer][n00][256 * 257 + j], wd.layers[layer][n01][0 * 257 + j]) << "layer " << layer << " col " << j;
		}
	}
	// LOD0 の値は全体場のスライス(= 全体場で計算した値)。
	for (uint32_t j = 0; j < 257; ++j)
		for (uint32_t i = 0; i < 257; ++i)
			ASSERT_EQ(wd.layers[0][n10][j * 257 + i], slope[j * w + 256 + i]);
	// LOD1(index 1)= 全体格子の偶数サンプル(高さと同じ 2:1 規則)。
	ASSERT_EQ(nodes.nodes[1].lod, 1u);
	for (uint32_t j = 0; j < 257; ++j)
		for (uint32_t i = 0; i < 257; ++i)
			ASSERT_EQ(wd.layers[1][1][j * 257 + i], curv[(2 * j) * w + 2 * i]) << i << "," << j;
}

TEST(TerrainWorldData, IncrementalUpdateMatchesFullRebuild)
{
	const uint32_t w{ 513 }, h{ 513 };
	std::vector<float> field{ MakeField(w, h) };
	std::vector<uint8_t> slope(field.size()), curv(field.size());
	BuildTerrainWorldDataField(field.data(), w, h, kSpacing, slope.data(), curv.data());

	std::mt19937 rng{ 12345u };
	std::uniform_int_distribution<uint32_t> pos{ 0, w - 1 };
	std::uniform_int_distribution<uint32_t> size{ 1, 40 };
	std::uniform_real_distribution<float> delta{ -3.0f, 3.0f };
	for (int step = 0; step < 64; ++step)
	{
		// ランダムな矩形の高さを変えて dirty 矩形として申告(境界・角・1 サンプルを含む)。
		TerrainWorldDataRect dirty{};
		dirty.x0 = pos(rng); dirty.z0 = pos(rng);
		dirty.x1 = (std::min)(dirty.x0 + size(rng), w); dirty.z1 = (std::min)(dirty.z0 + size(rng), h);
		if (step == 0) { dirty = TerrainWorldDataRect{ 0, 0, 1, 1 }; }
		if (step == 1) { dirty = TerrainWorldDataRect{ w - 1, h - 1, w, h }; }
		if (step == 2) { dirty = TerrainWorldDataRect{ 250, 0, 262, h }; } // セクタ境界をまたぐ帯
		const float d{ delta(rng) };
		for (uint32_t z = dirty.z0; z < dirty.z1; ++z)
			for (uint32_t x = dirty.x0; x < dirty.x1; ++x)
				field[z * w + x] += d;
		const TerrainWorldDataRect written{ UpdateTerrainWorldDataField(field.data(), w, h, kSpacing, dirty, slope.data(), curv.data()) };
		EXPECT_LE(written.x0 + kTerrainWorldDataMaxHalo, dirty.x0 + kTerrainWorldDataMaxHalo);
		EXPECT_GE(written.x1, dirty.x1);

		std::vector<uint8_t> fullSlope(field.size()), fullCurv(field.size());
		BuildTerrainWorldDataField(field.data(), w, h, kSpacing, fullSlope.data(), fullCurv.data());
		ASSERT_EQ(slope, fullSlope) << "step " << step;
		ASSERT_EQ(curv, fullCurv) << "step " << step;
	}
	// ハロ不足を意図的に再現すると一致しない(= ゲートが実際に効いている)。
	{
		TerrainWorldDataRect dirty{ 100, 100, 101, 101 };
		field[100 * w + 100] += 5.0f;
		std::vector<uint8_t> s2{ slope }, c2{ curv };
		// ハロ 0 の更新(1 テクセルだけ)。
		s2[100 * w + 100] = QuantizeTerrainSlope(ComputeTerrainSlopeDegrees(field.data(), w, h, kSpacing, 100, 100));
		std::vector<uint8_t> fullSlope(field.size());
		BuildTerrainWorldDataField(field.data(), w, h, kSpacing, fullSlope.data(), nullptr);
		EXPECT_NE(s2, fullSlope);
		UpdateTerrainWorldDataField(field.data(), w, h, kSpacing, dirty, slope.data(), curv.data());
		EXPECT_EQ(slope, fullSlope);
	}
}

TEST(TerrainWorldData, AnalyticHeightmapsMatchFormulas)
{
	if (!HasData()) GTEST_SKIP() << kDataDir << " が無い";
	// plane: h = 50 → 傾斜 0 / 曲率 0。
	{
		std::vector<float> f{};
		ASSERT_TRUE(LoadR16Field("plane", f));
		std::vector<uint8_t> s(f.size()), c(f.size());
		BuildTerrainWorldDataField(f.data(), kW, kW, kSpacing, s.data(), c.data());
		for (size_t i = 0; i < f.size(); ++i) { ASSERT_EQ(s[i], 0u) << i; ASSERT_EQ(c[i], kTerrainCurvatureZero) << i; }
	}
	// slope: h = 100 u、u = col/512、X = col·0.5 → dh/dX = 100/256 → 21.34°、曲率 0。
	{
		std::vector<float> f{};
		ASSERT_TRUE(LoadR16Field("slope", f));
		const float expectDeg{ Math::RadiansToDegrees(std::atan(100.0f / 256.0f)) };
		float maxErr{ 0.0f };
		for (uint32_t z = 0; z < kW; ++z)
			for (uint32_t x = 1; x + 1 < kW; ++x)
			{
				maxErr = (std::max)(maxErr, std::fabs(ComputeTerrainSlopeDegrees(f.data(), kW, kW, kSpacing, x, z) - expectDeg));
				ASSERT_NEAR(ComputeTerrainCurvature(f.data(), kW, kW, kSpacing, x, z), 0.0f, 0.02f); // R16 量子化ノイズ 1.5mm/0.5m
			}
		EXPECT_LT(maxErr, 0.3f) << "slope 傾斜(度)。R16 量子化(1.5mm)/1m = 0.09° 程度";
	}
	// sine: h = 50 + 50 sin(2π·4u)、u = X/256 → dh/dX = 50·(8π/256) cos、曲率 = 2 次差分/spacing。
	{
		std::vector<float> f{};
		ASSERT_TRUE(LoadR16Field("sine", f));
		const float kx{ Math::TwoPi * 4.0f / 256.0f };
		float slopeErr{ 0.0f }, curvErr{ 0.0f };
		for (uint32_t x = 1; x + 1 < kW; ++x)
		{
			const float X{ x * kSpacing };
			const float grad{ 50.0f * kx * std::cos(kx * X) };
			const float expectDeg{ Math::RadiansToDegrees(std::atan(std::fabs(grad))) };
			// 中央差分の解析値: (sin(k(X+s)) − sin(k(X−s))) / (2s) = cos(kX)·sin(ks)/s。
			const float cdGrad{ 50.0f * std::cos(kx * X) * std::sin(kx * kSpacing) / kSpacing };
			const float cdDeg{ Math::RadiansToDegrees(std::atan(std::fabs(cdGrad))) };
			slopeErr = (std::max)(slopeErr, std::fabs(ComputeTerrainSlopeDegrees(f.data(), kW, kW, kSpacing, x, 200) - cdDeg));
			// 2 次差分の解析値: 50·sin(kX)·(2cos(ks) − 2) / s(z 方向は 0)。
			const float cdCurv{ 50.0f * std::sin(kx * X) * (2.0f * std::cos(kx * kSpacing) - 2.0f) / kSpacing };
			curvErr = (std::max)(curvErr, std::fabs(ComputeTerrainCurvature(f.data(), kW, kW, kSpacing, x, 200) - cdCurv));
			(void)expectDeg;
		}
		EXPECT_LT(slopeErr, 0.5f);
		EXPECT_LT(curvErr, 0.02f);
	}
}
