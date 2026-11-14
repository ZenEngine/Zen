#include <gtest/gtest.h>

#include <ZnMeshCook/MeshReduction.h>
#include <ZnMeshCook/RenderMesh.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

// 資産の簡約の設定(MeshReductionSettings)→ cook の内部設定の入口(Docs/Design/MeshReduction.md)。
using namespace zen;

namespace
{
	// 波打つ格子(n × n の四角 = 2 n² 枚)。DAG が 2 段以上になる大きさで使う。
	RenderMeshData MakeWavyGrid(const uint32_t n)
	{
		RenderMeshData mesh{};
		for (uint32_t y = 0; y <= n; ++y)
		{
			for (uint32_t x = 0; x <= n; ++x)
			{
				const float u{ static_cast<float>(x) / static_cast<float>(n) };
				const float v{ static_cast<float>(y) / static_cast<float>(n) };
				StaticMeshVertex vertex{};
				vertex.position[0] = u * 4.0f;
				vertex.position[1] = 0.15f * std::sin(u * 9.0f) * std::cos(v * 7.0f);
				vertex.position[2] = v * 4.0f;
				vertex.normal[0] = 0.0f;
				vertex.normal[1] = 1.0f;
				vertex.normal[2] = 0.0f;
				vertex.uv[0] = u;
				vertex.uv[1] = v;
				vertex.tangent[0] = 1.0f;
				vertex.tangent[1] = 0.0f;
				vertex.tangent[2] = 0.0f;
				vertex.tangent[3] = 1.0f;
				mesh.vertices.push_back(vertex);
			}
		}
		for (uint32_t y = 0; y < n; ++y)
		{
			for (uint32_t x = 0; x < n; ++x)
			{
				const uint32_t i0{ y * (n + 1) + x };
				const uint32_t i1{ i0 + 1 };
				const uint32_t i2{ i0 + n + 1 };
				const uint32_t i3{ i2 + 1 };
				for (const uint32_t index : { i0, i2, i1, i1, i2, i3 })
				{
					mesh.indices.push_back(index);
				}
			}
		}
		StaticMeshSubMesh subMesh{};
		subMesh.firstIndex = 0;
		subMesh.indexCount = static_cast<uint32_t>(mesh.indices.size());
		subMesh.materialSlot = 0;
		mesh.subMeshes.push_back(subMesh);
		return mesh;
	}

	uint64_t FinestTriangleCount(const RenderMeshData& mesh)
	{
		uint64_t triangles{ 0 };
		for (size_t i = 0; i < mesh.meshlets.size(); ++i)
		{
			if (mesh.meshletCullInfo[i].lodError == 0.0f)
			{
				triangles += (mesh.meshlets[i].counts >> 8) & 0xFFu;
			}
		}
		return triangles;
	}
}

TEST(MeshReductionSettings, StandardIsTheStructDefaultCook)
{
	// Standard = MeshletBuildOptions{} に資産の欄を入れただけ。出来上がり(クラスタ・誤差)が引数なしの BuildMeshlets と同じ = 従来の cook を変えない。
	RenderMeshData byDefault{ MakeWavyGrid(48) };
	RenderMeshData bySettings{ byDefault };
	BuildMeshlets(byDefault);
	BuildMeshlets(bySettings, MakeMeshletBuildOptions(MeshReductionSettings{}));
	ASSERT_FALSE(byDefault.meshlets.empty());
	ASSERT_EQ(byDefault.meshlets.size(), bySettings.meshlets.size());
	ASSERT_EQ(byDefault.meshletTriangles, bySettings.meshletTriangles);
	ASSERT_EQ(byDefault.meshletVertices, bySettings.meshletVertices);
	ASSERT_EQ(byDefault.meshletCullInfo.size(), bySettings.meshletCullInfo.size());
	EXPECT_EQ(0, std::memcmp(byDefault.meshletCullInfo.data(), bySettings.meshletCullInfo.data(),
		byDefault.meshletCullInfo.size() * sizeof(MeshletCullInfo)));
}

TEST(MeshReductionSettings, HighIsThePresetAppliedToTheDefault)
{
	MeshReductionSettings settings{};
	settings.quality = MeshReductionQuality::High;
	const MeshletBuildOptions high{ MakeMeshletBuildOptions(settings) };
	MeshletBuildOptions expected{};
	ASSERT_TRUE(ApplyMeshletBuildVariant(expected, kMeshReductionHighPreset));
	EXPECT_EQ(MeshletSimplifier::Hoppe, high.simplifier);
	EXPECT_EQ(expected.simplifier, high.simplifier);
	EXPECT_EQ(expected.softNormalsWithinCharts, high.softNormalsWithinCharts);
	EXPECT_EQ(expected.hoppeErrorFromMeshopt, high.hoppeErrorFromMeshopt);
	EXPECT_TRUE(high.hoppeErrorFromMeshopt); // 誤差の尺度は Standard と同じ(同じ許容誤差で比べられる)
	EXPECT_EQ(expected.groupTargetClusters, high.groupTargetClusters);
	EXPECT_EQ(expected.hoppe.quadricUpdate, high.hoppe.quadricUpdate);
	EXPECT_EQ(expected.hoppe.weightsFromSource, high.hoppe.weightsFromSource);
	// Standard は簡約器を変えない。
	EXPECT_EQ(MeshletSimplifier::Meshopt, MakeMeshletBuildOptions(MeshReductionSettings{}).simplifier);
}

TEST(MeshReductionSettings, HighBuildsAValidDagWithFewerOrEqualCoarseTriangles)
{
	RenderMeshData mesh{ MakeWavyGrid(48) };
	MeshReductionSettings settings{};
	settings.quality = MeshReductionQuality::High;
	BuildMeshlets(mesh, MakeMeshletBuildOptions(settings));
	ASSERT_FALSE(mesh.meshlets.empty());
	ASSERT_EQ(mesh.meshlets.size(), mesh.meshletCullInfo.size());
	EXPECT_EQ(48u * 48u * 2u, FinestTriangleCount(mesh)); // 最細段は元の三角形のまま
	bool hasCoarse{ false };
	for (const MeshletCullInfo& info : mesh.meshletCullInfo)
	{
		EXPECT_TRUE(std::isfinite(info.lodError));
		EXPECT_GE(info.parentError, info.lodError); // 誤差は親に向かって単調
		hasCoarse |= info.lodError > 0.0f;
	}
	EXPECT_TRUE(hasCoarse);
}

TEST(MeshReductionSettings, KeepTriangleRatioIsClampedAndIgnoredForAggregates)
{
	MeshReductionSettings settings{};
	EXPECT_EQ(1.0f, EffectiveKeepTriangleRatio(settings));
	settings.keepTriangleRatio = 0.5f;
	EXPECT_EQ(0.5f, EffectiveKeepTriangleRatio(settings));
	EXPECT_EQ(0.5f, MakeMeshletBuildOptions(settings).lod0KeepRatio);
	for (const float invalid : { 0.0f, 0.01f, 1.0f, 2.0f, -1.0f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity() })
	{
		settings.keepTriangleRatio = invalid;
		EXPECT_EQ(1.0f, EffectiveKeepTriangleRatio(settings)) << invalid;
	}
	settings.keepTriangleRatio = 0.5f;
	settings.aggregate = true;
	EXPECT_EQ(1.0f, EffectiveKeepTriangleRatio(settings)); // 集合体は残す割合を使わない
	const MeshletBuildOptions options{ MakeMeshletBuildOptions(settings) };
	EXPECT_TRUE(options.aggregateGeometry);
	EXPECT_EQ(1.0f, options.lod0KeepRatio);
}

TEST(MeshReductionSettings, KeepTriangleRatioShrinksTheFinestLevel)
{
	RenderMeshData full{ MakeWavyGrid(48) };
	RenderMeshData half{ full };
	MeshReductionSettings settings{};
	BuildMeshlets(full, MakeMeshletBuildOptions(settings));
	settings.keepTriangleRatio = 0.5f;
	BuildMeshlets(half, MakeMeshletBuildOptions(settings));
	const uint64_t fullTriangles{ FinestTriangleCount(full) };
	const uint64_t halfTriangles{ FinestTriangleCount(half) };
	EXPECT_EQ(48u * 48u * 2u, fullTriangles);
	EXPECT_LT(halfTriangles, fullTriangles * 6 / 10);
	EXPECT_GT(halfTriangles, fullTriangles * 3 / 10);
}

TEST(MeshReductionSettings, QualityWireValuesAreFrozen)
{
	// C# の StaticMeshReductionQuality と同番号(資産に保存される値)。
	EXPECT_EQ(0u, static_cast<uint32_t>(MeshReductionQuality::Standard));
	EXPECT_EQ(1u, static_cast<uint32_t>(MeshReductionQuality::High));
	EXPECT_TRUE(IsValidMeshReductionQuality(0));
	EXPECT_TRUE(IsValidMeshReductionQuality(1));
	EXPECT_FALSE(IsValidMeshReductionQuality(2));
	EXPECT_FALSE(IsValidMeshReductionQuality(0xFFFFFFFFu));
}
