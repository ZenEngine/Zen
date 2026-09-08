// 植生の散布(Foliage.md M7 第 1 版): 決定性・局所安定・密度・半径・傾斜制限。
#include <gtest/gtest.h>

#include <ZnEngine/Foliage/FoliageScatter.h>

#include <cmath>
#include <vector>

using namespace zen;

namespace
{
	// 平面 + 一部が急斜面の合成地形(x > 20 で 60 度の坂)。
	class SyntheticSampler final : public ITerrainHeightSampler
	{
	public:
		bool Sample(float x, float z, float& outY, Vector3f& outNormal) const override
		{
			(void)z;
			if (x > 20.0f)
			{
				outY = 5.0f + (x - 20.0f) * std::tan(60.0f * 3.14159265f / 180.0f);
				const float nx{ -std::sin(60.0f * 3.14159265f / 180.0f) };
				outNormal = Vector3f{ nx, std::cos(60.0f * 3.14159265f / 180.0f), 0.0f };
				return true;
			}
			outY = 5.0f;
			outNormal = Vector3f{ 0.0f, 1.0f, 0.0f };
			return true;
		}
	};
}

TEST(FoliageScatterTest, IsDeterministicAndRespectsRadiusAndDensity)
{
	FoliageScatterParams params{};
	params.center = Vector3f{ 100.0f, 0.0f, -50.0f };
	params.radius = 40.0f;
	params.density = 3.0f; // 100 m² あたり 3 本 → 面積 5026 m² で ~150 本
	params.seed = 7;
	std::vector<FoliageScatterInstance> a{}, b{};
	GenerateFoliageScatter(params, nullptr, a);
	GenerateFoliageScatter(params, nullptr, b);
	ASSERT_EQ(a.size(), b.size());
	for (size_t i = 0; i < a.size(); ++i)
	{
		EXPECT_EQ(a[i].position.GetX(), b[i].position.GetX());
		EXPECT_EQ(a[i].position.GetZ(), b[i].position.GetZ());
		EXPECT_EQ(a[i].yawRadians, b[i].yawRadians);
		EXPECT_EQ(a[i].scale, b[i].scale);
	}
	const float expected{ params.density * 3.14159265f * params.radius * params.radius / 100.0f };
	EXPECT_GT(static_cast<float>(a.size()), expected * 0.8f);
	EXPECT_LT(static_cast<float>(a.size()), expected * 1.2f);
	for (const FoliageScatterInstance& instance : a)
	{
		const float dx{ instance.position.GetX() - params.center.GetX() };
		const float dz{ instance.position.GetZ() - params.center.GetZ() };
		EXPECT_LE(dx * dx + dz * dz, params.radius * params.radius + 1e-3f);
		EXPECT_NEAR(instance.position.GetY(), params.center.GetY() - params.sinkDepth, 1e-5f); // 平面
		EXPECT_GE(instance.scale, params.minScale);
		EXPECT_LE(instance.scale, params.maxScale);
	}
}

TEST(FoliageScatterTest, DifferentSeedsDifferAndNearbyCentersShareCells)
{
	FoliageScatterParams params{};
	params.radius = 30.0f;
	params.density = 2.0f;
	std::vector<FoliageScatterInstance> seed1{}, seed2{}, shifted{};
	params.seed = 1;
	GenerateFoliageScatter(params, nullptr, seed1);
	params.seed = 2;
	GenerateFoliageScatter(params, nullptr, seed2);
	ASSERT_FALSE(seed1.empty());
	bool anyDifferent{ false };
	for (size_t i = 0; i < seed1.size() && i < seed2.size(); ++i)
	{
		anyDifferent = anyDifferent || seed1[i].position.GetX() != seed2[i].position.GetX();
	}
	EXPECT_TRUE(anyDifferent);

	// 局所安定: 中心を 3m ずらしても、両方の円に入るセルの木は**同じ位置**に残る。
	params.seed = 1;
	params.center = Vector3f{ 3.0f, 0.0f, 0.0f };
	GenerateFoliageScatter(params, nullptr, shifted);
	size_t shared{ 0 };
	for (const FoliageScatterInstance& original : seed1)
	{
		for (const FoliageScatterInstance& moved : shifted)
		{
			if (original.position.GetX() == moved.position.GetX() && original.position.GetZ() == moved.position.GetZ())
			{
				++shared;
				break;
			}
		}
	}
	EXPECT_GT(shared, seed1.size() * 3 / 4) << "中心を少し動かしただけで大半の木が入れ替わった(局所安定が壊れている)";
}

TEST(FoliageScatterTest, TerrainSamplerSnapsHeightAndSkipsSteepSlopes)
{
	FoliageScatterParams params{};
	params.center = Vector3f{ 20.0f, 0.0f, 0.0f };
	params.radius = 30.0f;
	params.density = 4.0f;
	params.slopeLimitDegrees = 35.0f;
	params.sinkDepth = 0.0f;
	const SyntheticSampler sampler{};
	std::vector<FoliageScatterInstance> out{};
	GenerateFoliageScatter(params, &sampler, out);
	ASSERT_FALSE(out.empty());
	for (const FoliageScatterInstance& instance : out)
	{
		EXPECT_LE(instance.position.GetX(), 20.0f + 1e-3f) << "60 度の坂に置かれた";
		EXPECT_NEAR(instance.position.GetY(), 5.0f, 1e-4f) << "地形高さへ接地していない";
	}
}

namespace
{
	// x < 0 で 0、x >= 0 で 1 の密度(半分だけ木が生える)。
	class HalfDensity final : public IDensitySampler
	{
	public:
		float Density(float x, float) const override { return x >= 0.0f ? 1.0f : 0.0f; }
	};
}

TEST(FoliageScatterTest, GenerationCircleFollowsCameraAndKeepsCellIdentity)
{
	// カメラ追従: 生成円の外は置かない。生成円を動かしても両方に入るセルの木は同じ位置(セル座標はワールド格子)。
	FoliageScatterParams params{};
	params.radius = 200.0f;      // 大きな森
	params.density = 2.0f;
	params.maxInstances = 100000;
	params.generationRadius = 30.0f;
	params.generationCenter = Vector3f{ 50.0f, 0.0f, 10.0f };
	std::vector<FoliageScatterInstance> near{};
	std::vector<uint32_t> nearCells{};
	GenerateFoliageScatter(params, nullptr, near, &nearCells);
	ASSERT_FALSE(near.empty());
	const FoliageScatterGrid grid{ ComputeFoliageScatterGrid(params) };
	EXPECT_LE(grid.CellCount(), 4096u) << "生成円(30m)の格子は散布円(200m)より遥かに小さい";
	for (const FoliageScatterInstance& instance : near)
	{
		const float gx{ instance.position.GetX() - 50.0f };
		const float gz{ instance.position.GetZ() - 10.0f };
		EXPECT_LE(gx * gx + gz * gz, 30.0f * 30.0f + 1e-3f);
	}
	params.generationCenter = Vector3f{ 55.0f, 0.0f, 12.0f };
	std::vector<FoliageScatterInstance> moved{};
	GenerateFoliageScatter(params, nullptr, moved, nullptr);
	size_t shared{ 0 };
	for (const FoliageScatterInstance& a : near)
	{
		for (const FoliageScatterInstance& b : moved)
		{
			if (a.position.GetX() == b.position.GetX() && a.position.GetZ() == b.position.GetZ()) { ++shared; break; }
		}
	}
	EXPECT_GT(shared, near.size() / 2) << "生成円を少し動かしただけで木が入れ替わった";
}

TEST(FoliageScatterTest, DensitySamplerGatesCells)
{
	FoliageScatterParams params{};
	params.radius = 40.0f;
	params.density = 3.0f;
	const HalfDensity density{};
	std::vector<FoliageScatterInstance> out{};
	GenerateFoliageScatter(params, nullptr, out, nullptr, &density);
	ASSERT_FALSE(out.empty());
	for (const FoliageScatterInstance& instance : out)
	{
		EXPECT_GE(instance.position.GetX(), 0.0f) << "密度 0 の側に置かれた";
	}
	std::vector<FoliageScatterInstance> uniform{};
	GenerateFoliageScatter(params, nullptr, uniform, nullptr);
	EXPECT_GT(out.size(), uniform.size() / 3);
	EXPECT_LT(out.size(), uniform.size() * 2 / 3);
}

