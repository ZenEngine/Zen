// サブメッシュの UV 密度(Docs/Design/VideoMemoryBudget.md §8.5): 見積もりは密度で割る(画面上の UV 1 単位 =
// 1/密度 物体単位)ので、密度が低い面ほど細かい mip が要る。代表値は低密度側(面積重み 10 パーセンタイル)を採る。
#include <gtest/gtest.h>

#include <ZnMeshCook/RenderMesh.h>

#include <cmath>
#include <cstdint>
#include <vector>

using namespace zen;

namespace
{
	/** 直角二等辺三角形(物体空間の脚 = worldLeg、UV の脚 = uvLeg)を 1 枚足す。密度 = uvLeg / worldLeg。 */
	void AddTriangle(RenderMeshData& mesh, const float worldLeg, const float uvLeg, const float x)
	{
		const uint32_t base{ static_cast<uint32_t>(mesh.vertices.size()) };
		const float positions[3][3]{ { x, 0.0f, 0.0f }, { x + worldLeg, 0.0f, 0.0f }, { x, worldLeg, 0.0f } };
		const float uvs[3][2]{ { 0.0f, 0.0f }, { uvLeg, 0.0f }, { 0.0f, uvLeg } };
		for (uint32_t corner{ 0 }; corner < 3; ++corner)
		{
			StaticMeshVertex vertex{};
			vertex.position[0] = positions[corner][0];
			vertex.position[1] = positions[corner][1];
			vertex.position[2] = positions[corner][2];
			vertex.uv[0] = uvs[corner][0];
			vertex.uv[1] = uvs[corner][1];
			mesh.vertices.push_back(vertex);
			mesh.indices.push_back(base + corner);
		}
	}
}

// 面積 9・密度 4 の面と、面積 1・密度 1 の面が混ざったサブメッシュ → 代表値は低密度側の 1
// (高密度側の 90 パーセンタイル = 4 を採ると、密度 1 の面が要る細かい mip を 2 段落とす)。
TEST(MeshUvDensity, RepresentsTheLowDensitySideSoFinerMipsAreKept)
{
	RenderMeshData mesh{};
	const float denseLeg{ std::sqrt(18.0f) }; // 面積 9
	AddTriangle(mesh, denseLeg, denseLeg * 4.0f, 0.0f);
	const float sparseLeg{ std::sqrt(2.0f) }; // 面積 1
	AddTriangle(mesh, sparseLeg, sparseLeg * 1.0f, 100.0f);
	mesh.subMeshes.push_back(StaticMeshSubMesh{ .firstIndex = 0, .indexCount = 6, .materialSlot = 0 });

	// UV が潰れた(面積 0)三角形だけのサブメッシュ = 密度は定義できない(0 = 不明)。
	const uint32_t degenerateFirst{ static_cast<uint32_t>(mesh.indices.size()) };
	AddTriangle(mesh, 1.0f, 0.0f, 200.0f);
	mesh.subMeshes.push_back(StaticMeshSubMesh{ .firstIndex = degenerateFirst, .indexCount = 3, .materialSlot = 1 });

	const std::vector<float> densities{ ComputeSubMeshUvDensity(mesh) };
	ASSERT_EQ(densities.size(), 2u);
	EXPECT_NEAR(densities[0], 1.0f, 1.0e-4f) << "高密度側を代表にしている(低密度の面の mip が足りなくなる)";
	EXPECT_EQ(densities[1], 0.0f);
}

// 一様な密度なら、どのパーセンタイルでもその値(UV 2 倍 = 密度 2 倍)。
TEST(MeshUvDensity, UniformDensityIsExact)
{
	RenderMeshData mesh{};
	AddTriangle(mesh, 2.0f, 1.0f, 0.0f);
	AddTriangle(mesh, 3.0f, 1.5f, 10.0f);
	mesh.subMeshes.push_back(StaticMeshSubMesh{ .firstIndex = 0, .indexCount = 6, .materialSlot = 0 });
	const std::vector<float> densities{ ComputeSubMeshUvDensity(mesh) };
	ASSERT_EQ(densities.size(), 1u);
	EXPECT_NEAR(densities[0], 0.5f, 1.0e-5f);
}
