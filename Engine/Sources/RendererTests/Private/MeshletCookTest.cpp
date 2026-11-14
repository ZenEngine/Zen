#include "TestPaths.h" // FindSandboxCookedDir(§64 の比較の入力の置き場)
#include "MeshletAuditSources.h" // §64 の実アセットのひび割れ検査
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <gtest/gtest.h>

#include <ZnMeshCook/ClusterPartition.h>
#include <ZnMeshCook/GraphPartition.h>
#include <ZnMeshCook/HoppeSimplify.h>
#include <ZnMeshCook/ImportedMeshGeometry.h> // §97 の計測(実資産を cook ホストと同じ入力で読む)
#include <ZnMeshCook/MeshVertexPack.h> // §97.4 の計測(16 B パックで一意な頂点を数える)
#include <ZnMeshCook/RenderMesh.h>
#include <ZnMeshCook/MeshStreamingLayout.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnCore/Misc/ThirdPartyWarnings.h>

ZEN_THIRD_PARTY_INCLUDES_START
#include <meshoptimizer.h>
ZEN_THIRD_PARTY_INCLUDES_END
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Logging/Log.h>
#include "MeshletBoundsTestUtil.h"

#include <array>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <limits>
#include <map>
#include <set>
#include <string_view>
#include <utility>
#include <vector>
#include <ZenTesting/TempDirectory.h>

using namespace zen;

namespace
{
	// 平面グリッド(cellsX × cellsZ)。前半セル = slot0 / 後半セル = slot3 の 2 サブメッシュ構成。
	// LOD 簡約が確実に進む程度に密にする。amplitude>0 で高さに起伏を付ける(平面は簡約誤差が ~0 に
	// なり LOD 誤差が意味を持たないため、DAG 誤差テストは起伏付きを使う)。
	RenderMeshData MakeGridMesh(const uint32_t cellsX, const uint32_t cellsZ, const float amplitude = 0.0f)
	{
		RenderMeshData mesh{};
		for (uint32_t z = 0; z <= cellsZ; ++z)
		{
			for (uint32_t x = 0; x <= cellsX; ++x)
			{
				StaticMeshVertex v{};
				v.position[0] = static_cast<float>(x);
				v.position[1] = amplitude * std::sin(static_cast<float>(x) * 0.5f) * std::cos(static_cast<float>(z) * 0.5f);
				v.position[2] = static_cast<float>(z);
				v.normal[1] = 1.0f;
				v.uv[0] = static_cast<float>(x) / static_cast<float>(cellsX);
				v.uv[1] = static_cast<float>(z) / static_cast<float>(cellsZ);
				mesh.vertices.push_back(v);
			}
		}
		const auto vertexAt{ [&](uint32_t x, uint32_t z) { return z * (cellsX + 1) + x; } };
		const uint32_t splitZ{ cellsZ / 2 };
		std::vector<uint32_t> front{};
		std::vector<uint32_t> back{};
		for (uint32_t z = 0; z < cellsZ; ++z)
		{
			std::vector<uint32_t>& indices{ z < splitZ ? front : back };
			for (uint32_t x = 0; x < cellsX; ++x)
			{
				const uint32_t i00{ vertexAt(x, z) }, i10{ vertexAt(x + 1, z) };
				const uint32_t i01{ vertexAt(x, z + 1) }, i11{ vertexAt(x + 1, z + 1) };
				indices.insert(indices.end(), { i00, i01, i10, i10, i01, i11 });
			}
		}
		mesh.subMeshes.push_back(StaticMeshSubMesh{
			.firstIndex = 0, .indexCount = static_cast<uint32_t>(front.size()), .materialSlot = 0 });
		mesh.subMeshes.push_back(StaticMeshSubMesh{
			.firstIndex = static_cast<uint32_t>(front.size()),
			.indexCount = static_cast<uint32_t>(back.size()), .materialSlot = 3 });
		mesh.indices = std::move(front);
		mesh.indices.insert(mesh.indices.end(), back.begin(), back.end());
		mesh.boundsMin = Vector3f{ 0.0f, 0.0f, 0.0f };
		mesh.boundsMax = Vector3f{ static_cast<float>(cellsX), 0.0f, static_cast<float>(cellsZ) };
		return mesh;
	}

	[[nodiscard]] uint32_t VertexCountOf(const StaticMeshMeshlet& meshlet) { return meshlet.counts & 0xFF; }
	[[nodiscard]] uint32_t TriCountOf(const StaticMeshMeshlet& meshlet) { return (meshlet.counts >> 8) & 0xFF; }
	[[nodiscard]] uint32_t SlotOf(const StaticMeshMeshlet& meshlet) { return meshlet.counts >> 16; }

	// クラスタの三角形ごとの slot(多材質なら三角形語の直後の範囲表を復号。MeshletMultiMaterialClusters.md F2)。表が壊れていれば空。
	[[nodiscard]] std::vector<uint32_t> TriangleSlotsOf(const RenderMeshData& mesh, const StaticMeshMeshlet& meshlet)
	{
		const uint32_t triangleCount{ TriCountOf(meshlet) };
		if (!MeshletIsMultiMaterial(meshlet))
		{
			return std::vector<uint32_t>(triangleCount, MeshletSingleMaterialSlot(meshlet));
		}
		std::vector<uint32_t> slots{};
		for (uint32_t r = 0; r < MeshletMaterialTableWords(meshlet); ++r)
		{
			const MeshletMaterialRange range{ UnpackMeshletMaterialRange(mesh.meshletTriangles[meshlet.triangleOffset + triangleCount + r]) };
			if (range.firstTriangle != slots.size())
			{
				return {};
			}
			slots.insert(slots.end(), range.triangleCount, range.slot);
		}
		return slots.size() == triangleCount ? slots : std::vector<uint32_t>{};
	}

	// meshlet の三角形をグローバル頂点 index の三つ組へ展開する。
	[[nodiscard]] std::vector<std::array<uint32_t, 3>> ExpandTriangles(
		const RenderMeshData& mesh, const StaticMeshMeshlet& meshlet)
	{
		std::vector<std::array<uint32_t, 3>> triangles{};
		for (uint32_t t = 0; t < TriCountOf(meshlet); ++t)
		{
			const uint32_t packed{ mesh.meshletTriangles[meshlet.triangleOffset + t] };
			const uint32_t local[3]{ packed & 0xFF, (packed >> 8) & 0xFF, (packed >> 16) & 0xFF };
			std::array<uint32_t, 3> triangle{};
			for (int corner = 0; corner < 3; ++corner)
			{
				triangle[corner] = mesh.meshletVertices[meshlet.vertexOffset + local[corner]];
			}
			triangles.push_back(triangle);
		}
		return triangles;
	}

	// ---- DAG グループの外周(ひび割れ検査)----
	using PositionKey = std::array<float, 3>;
	using PositionEdge = std::pair<PositionKey, PositionKey>;

	[[nodiscard]] PositionKey PositionOf(const RenderMeshData& mesh, const uint32_t vertex)
	{
		const StaticMeshVertex& v{ mesh.vertices[vertex] };
		return PositionKey{ v.position[0], v.position[1], v.position[2] };
	}

	[[nodiscard]] PositionEdge MakePositionEdge(const PositionKey& a, const PositionKey& b)
	{
		return a < b ? PositionEdge{ a, b } : PositionEdge{ b, a };
	}

	// 三角形群の外周の辺(位置で比べる。1 枚の三角形にしか使われない辺)。位置の潰れた三角形は数えない。
	[[nodiscard]] std::set<PositionEdge> BoundaryEdgesOf(const std::vector<std::array<PositionKey, 3>>& triangles)
	{
		std::map<PositionEdge, uint32_t> useCount{};
		for (const std::array<PositionKey, 3>& t : triangles)
		{
			if (t[0] == t[1] || t[1] == t[2] || t[2] == t[0])
			{
				continue;
			}
			for (uint32_t e = 0; e < 3; ++e)
			{
				++useCount[MakePositionEdge(t[e], t[(e + 1) % 3])];
			}
		}
		std::set<PositionEdge> boundary{};
		for (const auto& [edge, count] : useCount)
		{
			if (count == 1)
			{
				boundary.insert(edge);
			}
		}
		return boundary;
	}

	[[nodiscard]] std::vector<std::array<PositionKey, 3>> PositionTrianglesOf(
		const RenderMeshData& mesh, const std::vector<uint32_t>& meshletIndices)
	{
		std::vector<std::array<PositionKey, 3>> triangles{};
		for (const uint32_t m : meshletIndices)
		{
			for (const std::array<uint32_t, 3>& t : ExpandTriangles(mesh, mesh.meshlets[m]))
			{
				triangles.push_back({ PositionOf(mesh, t[0]), PositionOf(mesh, t[1]), PositionOf(mesh, t[2]) });
			}
		}
		return triangles;
	}

	/**
	* ひび割れが起きない条件: DAG の各グループで、まとめた子(members)の外周と簡約した親(generated)の外周が
	* 位置で完全に一致する(隣のグループ・隣のサブメッシュ・途中で根に確定したクラスタのどれと並んで描かれても縁が合う)。
	* メッシュ自体の開いた縁(隣が無い)だけで出来た辺は比べない。食い違ったグループ数を返す。
	*/
	[[nodiscard]] uint32_t CountDagGroupsWithBoundaryMismatch(const RenderMeshData& mesh)
	{
		std::vector<std::array<PositionKey, 3>> lod0{};
		for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
		{
			lod0.push_back({ PositionOf(mesh, mesh.indices[i]), PositionOf(mesh, mesh.indices[i + 1]),
				PositionOf(mesh, mesh.indices[i + 2]) });
		}
		std::set<PositionKey> openBorder{};
		for (const PositionEdge& edge : BoundaryEdgesOf(lod0))
		{
			openBorder.insert(edge.first);
			openBorder.insert(edge.second);
		}
		uint32_t mismatched{ 0 };
		for (const MeshletDagGroup& group : mesh.dagGroups)
		{
			const auto filtered = [&](const std::set<PositionEdge>& edges)
			{
				std::set<PositionEdge> result{};
				for (const PositionEdge& edge : edges)
				{
					if (!openBorder.contains(edge.first) || !openBorder.contains(edge.second))
					{
						result.insert(edge);
					}
				}
				return result;
			};
			const std::set<PositionEdge> members{ filtered(BoundaryEdgesOf(PositionTrianglesOf(mesh, group.members))) };
			const std::set<PositionEdge> generated{ filtered(BoundaryEdgesOf(PositionTrianglesOf(mesh, group.generated))) };
			mismatched += members == generated ? 0u : 1u;
		}
		return mismatched;
	}

	// ワインディング(巡回順)を保ったまま比較できるよう、最小 index が先頭になるまで回転する。
	[[nodiscard]] std::array<uint32_t, 3> RotateMinFirst(std::array<uint32_t, 3> triangle)
	{
		while (triangle[0] != std::min({ triangle[0], triangle[1], triangle[2] }))
		{
			triangle = { triangle[1], triangle[2], triangle[0] };
		}
		return triangle;
	}
}

TEST(MeshletCookTest, CoversAllTrianglesAtLod0)
{
	RenderMeshData mesh{ MakeGridMesh(32, 32) };
	BuildMeshlets(mesh);
	ASSERT_FALSE(mesh.meshletLods.empty());

	std::multiset<std::array<uint32_t, 3>> expected{};
	for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
	{
		expected.insert(RotateMinFirst({ mesh.indices[i], mesh.indices[i + 1], mesh.indices[i + 2] }));
	}
	std::multiset<std::array<uint32_t, 3>> actual{};
	const StaticMeshMeshletLod& lod0{ mesh.meshletLods[0] };
	EXPECT_EQ(lod0.meshletOffset, 0u);
	EXPECT_FLOAT_EQ(lod0.error, 0.0f);
	for (uint32_t m = 0; m < lod0.meshletCount; ++m)
	{
		for (const std::array<uint32_t, 3>& triangle : ExpandTriangles(mesh, mesh.meshlets[m]))
		{
			actual.insert(RotateMinFirst(triangle));
		}
	}
	// LOD0 は原メッシュの完全分割(欠けも重複もなく、ワインディングも保存)。
	EXPECT_EQ(expected, actual);
}

TEST(MeshletCookTest, RespectsMeshletLimits)
{
	RenderMeshData mesh{ MakeGridMesh(32, 32) };
	BuildMeshlets(mesh);
	ASSERT_FALSE(mesh.meshlets.empty());

	for (const StaticMeshMeshlet& meshlet : mesh.meshlets)
	{
		const uint32_t vertexCount{ VertexCountOf(meshlet) };
		const uint32_t triCount{ TriCountOf(meshlet) };
		EXPECT_GT(triCount, 0u);
		EXPECT_LE(vertexCount, kMeshletMaxVertices);
		EXPECT_LE(triCount, kMeshletMaxTriangles);
		ASSERT_LE(static_cast<size_t>(meshlet.vertexOffset) + vertexCount, mesh.meshletVertices.size());
		ASSERT_LE(static_cast<size_t>(meshlet.triangleOffset) + triCount, mesh.meshletTriangles.size());
		for (uint32_t t = 0; t < triCount; ++t)
		{
			const uint32_t packed{ mesh.meshletTriangles[meshlet.triangleOffset + t] };
			EXPECT_LT(packed & 0xFF, vertexCount);
			EXPECT_LT((packed >> 8) & 0xFF, vertexCount);
			EXPECT_LT((packed >> 16) & 0xFF, vertexCount);
			EXPECT_EQ(packed >> 24, 0u); // 上位 8bit は未使用
		}
		for (uint32_t v = 0; v < vertexCount; ++v)
		{
			EXPECT_LT(mesh.meshletVertices[meshlet.vertexOffset + v], mesh.vertices.size());
		}
	}
}

// 材質の運び(MeshletMultiMaterialClusters.md K2〜K6): LOD0 のクラスタは単一材質で自分の slot の頂点だけを使い、DAG(メッシュ全体で 1 本)の
// 粗い段には材質をまたぐクラスタ(範囲表あり)ができる。全三角形の slot はサブメッシュの slot のどれかで、範囲表は不変条件を満たす。
TEST(MeshletCookTest, KeepsMaterialSlotPartition)
{
	RenderMeshData mesh{ MakeGridMesh(32, 32) };
	const uint32_t originalVertexCount{ static_cast<uint32_t>(mesh.vertices.size()) };
	BuildMeshlets(mesh);
	ASSERT_FALSE(mesh.meshlets.empty());
	const uint32_t lod0Count{ mesh.meshletLods[0].meshletCount };

	// サブメッシュ(slot)ごとの「使ってよい頂点集合」(LOD0 のクラスタだけ見る)。
	std::array<std::set<uint32_t>, 2> allowed{};
	for (size_t s = 0; s < mesh.subMeshes.size(); ++s)
	{
		const StaticMeshSubMesh& subMesh{ mesh.subMeshes[s] };
		for (uint32_t i = 0; i < subMesh.indexCount; ++i)
		{
			allowed[s].insert(mesh.indices[subMesh.firstIndex + i]);
		}
	}
	std::string tableError{};
	EXPECT_TRUE(ValidateMeshletMaterialTables(Span<const StaticMeshMeshlet>{ mesh.meshlets.data(), mesh.meshlets.size() },
		Span<const uint32_t>{ mesh.meshletTriangles.data(), mesh.meshletTriangles.size() }, 0, 3, &tableError)) << tableError;
	uint32_t multiMaterialClusters{ 0 };
	for (uint32_t m = 0; m < mesh.meshlets.size(); ++m)
	{
		const StaticMeshMeshlet& meshlet{ mesh.meshlets[m] };
		const std::vector<uint32_t> slots{ TriangleSlotsOf(mesh, meshlet) };
		ASSERT_EQ(slots.size(), TriCountOf(meshlet)) << "クラスタ " << m << " の範囲表が三角形を覆わない";
		for (const uint32_t slot : slots)
		{
			ASSERT_TRUE(slot == 0 || slot == 3) << "クラスタ " << m;
		}
		EXPECT_TRUE(std::is_sorted(slots.begin(), slots.end())) << "クラスタ " << m << " の三角形が slot 順でない";
		multiMaterialClusters += MeshletIsMultiMaterial(meshlet) ? 1u : 0u;
		if (m >= lod0Count)
		{
			continue;
		}
		ASSERT_FALSE(MeshletIsMultiMaterial(meshlet)) << "LOD0 のクラスタ " << m << " が多材質";
		const std::set<uint32_t>& vertexSet{ allowed[SlotOf(meshlet) == 0 ? 0 : 1] };
		for (uint32_t v = 0; v < VertexCountOf(meshlet); ++v)
		{
			const uint32_t vertex{ mesh.meshletVertices[meshlet.vertexOffset + v] };
			EXPECT_TRUE(vertex >= originalVertexCount || vertexSet.contains(vertex));
		}
	}
	EXPECT_GT(multiMaterialClusters, 0u) << "粗い段に材質をまたぐクラスタが無い(DAG がサブメッシュごとのまま)";
}

// 3b(lod0WholeMesh): LOD0 もメッシュ全体で 1 回のクラスタ化。LOD0 のクラスタも材質をまたいで範囲表を持ち、LOD0 の (三角形, slot) の多重集合は
// 元のメッシュ(サブメッシュの三角形とその slot)と一致する(巡回は同一視・鏡映は区別)。既定(false)の LOD0 は単一材質のまま。
TEST(MeshletCookTest, Lod0WholeMeshKeepsTrianglesAndSlots)
{
	const auto canonical = [](std::array<uint32_t, 3> t, const uint32_t slot)
	{
		while (t[0] > t[1] || t[0] > t[2])
		{
			t = { t[1], t[2], t[0] };
		}
		return std::array<uint32_t, 4>{ t[0], t[1], t[2], slot };
	};
	RenderMeshData mesh{ MakeGridMesh(32, 32) };
	std::vector<std::array<uint32_t, 4>> expected{};
	for (const StaticMeshSubMesh& subMesh : mesh.subMeshes)
	{
		for (uint32_t i = 0; i + 2 < subMesh.indexCount; i += 3)
		{
			const uint32_t* t{ mesh.indices.data() + subMesh.firstIndex + i };
			expected.push_back(canonical({ t[0], t[1], t[2] }, subMesh.materialSlot));
		}
	}
	MeshletBuildOptions options{};
	options.lod0WholeMesh = true;
	BuildMeshlets(mesh, options);
	ASSERT_FALSE(mesh.meshlets.empty());
	std::string tableError{};
	EXPECT_TRUE(ValidateMeshletMaterialTables(Span<const StaticMeshMeshlet>{ mesh.meshlets.data(), mesh.meshlets.size() },
		Span<const uint32_t>{ mesh.meshletTriangles.data(), mesh.meshletTriangles.size() }, 0, 3, &tableError)) << tableError;
	std::vector<std::array<uint32_t, 4>> actual{};
	uint32_t lod0MultiMaterial{ 0 };
	for (uint32_t m = 0; m < mesh.meshletLods[0].meshletCount; ++m)
	{
		const StaticMeshMeshlet& meshlet{ mesh.meshlets[m] };
		const std::vector<uint32_t> slots{ TriangleSlotsOf(mesh, meshlet) };
		ASSERT_EQ(slots.size(), TriCountOf(meshlet)) << "LOD0 のクラスタ " << m << " の範囲表が三角形を覆わない";
		const std::vector<std::array<uint32_t, 3>> triangles{ ExpandTriangles(mesh, meshlet) };
		for (size_t t = 0; t < triangles.size(); ++t)
		{
			actual.push_back(canonical(triangles[t], slots[t]));
		}
		lod0MultiMaterial += MeshletIsMultiMaterial(meshlet) ? 1u : 0u;
	}
	std::sort(expected.begin(), expected.end());
	std::sort(actual.begin(), actual.end());
	EXPECT_EQ(actual, expected) << "LOD0 の (三角形, slot) が元のメッシュと一致しない";
	EXPECT_GT(lod0MultiMaterial, 0u) << "LOD0 に材質をまたぐクラスタが無い(3b が効いていない)";
	EXPECT_EQ(CountDagGroupsWithBoundaryMismatch(mesh), 0u);
}

// 範囲表の作り方(純関数。K6): 三角形を slot 順に安定に並べ、slot 昇順・連続・全体を覆う範囲表を作る。1 材質なら範囲 1 つ。
TEST(MeshletCookTest, MaterialTableSortsAndCoversTriangles)
{
	const std::vector<uint32_t> slots{ 3, 0, 3, 1, 0, 0, 3, 1 };
	std::vector<uint32_t> triangles{};
	for (uint32_t t = 0; t < slots.size(); ++t)
	{
		triangles.insert(triangles.end(), { t * 3, t * 3 + 1, t * 3 + 2 }); // 三角形 t の印 = 3t
	}
	const MeshletMaterialTable table{ BuildMeshletMaterialTable(triangles, slots) };
	// 正解をテストが自前で作る(slot ごとに入力の順のまま)。
	std::vector<uint32_t> expectedOrder{};
	for (const uint32_t slot : { 0u, 1u, 3u })
	{
		for (uint32_t t = 0; t < slots.size(); ++t)
		{
			if (slots[t] == slot)
			{
				expectedOrder.push_back(t);
			}
		}
	}
	ASSERT_EQ(table.triangles.size(), triangles.size());
	for (size_t k = 0; k < expectedOrder.size(); ++k)
	{
		EXPECT_EQ(table.triangles[k * 3], expectedOrder[k] * 3) << "安定ソートでない(" << k << ")";
		EXPECT_EQ(table.triangleSlots[k], slots[expectedOrder[k]]);
	}
	const std::vector<MeshletMaterialRange> expectedRanges{ { 0, 0, 3 }, { 1, 3, 2 }, { 3, 5, 3 } };
	EXPECT_EQ(table.ranges, expectedRanges);
	for (const MeshletMaterialRange& range : table.ranges)
	{
		EXPECT_EQ(UnpackMeshletMaterialRange(PackMeshletMaterialRange(range)), range);
	}
	const MeshletMaterialTable single{ BuildMeshletMaterialTable({ 0, 1, 2, 3, 4, 5 }, { 7, 7 }) };
	ASSERT_EQ(single.ranges.size(), 1u);
	EXPECT_EQ(single.ranges[0], (MeshletMaterialRange{ 7, 0, 2 }));
}

// 三角形の同一性の引き(純関数。K5): 順序付きの 3 つ組の多重集合で引き、巡回は引くが鏡映は引かない。1 回引くと消費する。
TEST(MeshletCookTest, TriangleIdentityLookupRules)
{
	// 三角形 0 = (1,2,3)、1 = (1,2,3)(重複)、2 = (1,3,2)(鏡映)、3 = (4,5,6)。
	MeshletTriangleIdentityIndex index{ std::vector<uint32_t>{ 1, 2, 3, 1, 2, 3, 1, 3, 2, 4, 5, 6 } };
	EXPECT_EQ(index.Take(1, 2, 3), 0u);
	EXPECT_EQ(index.Take(2, 3, 1), 1u) << "巡回を引かない";
	EXPECT_EQ(index.Take(1, 2, 3), UINT32_MAX) << "消費し尽くした組を引いた";
	EXPECT_EQ(index.Take(3, 2, 1), 2u) << "鏡映の入力を巡回で引けない";
	EXPECT_EQ(index.Take(4, 6, 5), UINT32_MAX) << "鏡映を引いた(表裏を区別しない)";
	EXPECT_FALSE(index.AllConsumed());
	EXPECT_EQ(index.Take(5, 6, 4), 3u);
	EXPECT_TRUE(index.AllConsumed());
}

// メッシュ全体で 1 本の DAG(K1): 2 サブメッシュの格子で根はサブメッシュ数以下まで縮み、粗い段のグループは両方の材質を含む。
// 従来経路(wholeMeshDag = false)はサブメッシュごとの DAG(多材質クラスタなし・境界の固定あり)のまま。
TEST(MeshletCookTest, WholeMeshDagRootsBelowSubmeshCount)
{
	const auto build = [](const bool wholeMeshDag, MeshletBuildDiagnostics& diagnostics)
	{
		RenderMeshData mesh{ MakeGridMesh(64, 64, 1.5f) };
		MeshletBuildOptions options{};
		options.wholeMeshDag = wholeMeshDag;
		options.diagnostics = &diagnostics;
		BuildMeshlets(mesh, options);
		return mesh;
	};
	MeshletBuildDiagnostics wholeDiagnostics{};
	const RenderMeshData whole{ build(true, wholeDiagnostics) };
	MeshletBuildDiagnostics legacyDiagnostics{};
	const RenderMeshData legacy{ build(false, legacyDiagnostics) };
	const MeshletDagMetrics wholeMetrics{ ComputeMeshletDagMetrics(whole) };
	const MeshletDagMetrics legacyMetrics{ ComputeMeshletDagMetrics(legacy) };
	std::printf("[wholedag] roots whole=%u legacy=%u clusters whole=%zu legacy=%zu\n", wholeMetrics.rootClusterCount,
		legacyMetrics.rootClusterCount, whole.meshlets.size(), legacy.meshlets.size());
	EXPECT_GE(legacyMetrics.rootClusterCount, 2u) << "前提: 従来経路はサブメッシュごとに根がある";
	EXPECT_LT(wholeMetrics.rootClusterCount, legacyMetrics.rootClusterCount) << "全体 DAG の根がサブメッシュごとより減らない";
	// 粗い段に両方の材質を含むグループがある(グループ化がサブメッシュをまたぐ)。
	uint64_t groupsMultiMaterial{ 0 };
	uint64_t clustersMultiMaterial{ 0 };
	uint64_t lockedSubmeshBorder{ 0 };
	for (const MeshletBuildLevelDiagnostics& level : wholeDiagnostics.levels)
	{
		groupsMultiMaterial += level.groupsMultiMaterial;
		clustersMultiMaterial += level.clustersMultiMaterial;
		lockedSubmeshBorder += level.lockedSubmeshBorder;
	}
	EXPECT_GT(groupsMultiMaterial, 0u);
	EXPECT_GT(clustersMultiMaterial, 0u);
	EXPECT_EQ(lockedSubmeshBorder, 0u) << "全体 DAG でサブメッシュ境界を固定した";
	uint64_t legacyMultiMaterial{ 0 };
	uint64_t legacyLocked{ 0 };
	for (const MeshletBuildLevelDiagnostics& level : legacyDiagnostics.levels)
	{
		legacyMultiMaterial += level.groupsMultiMaterial + level.clustersMultiMaterial;
		legacyLocked += level.lockedSubmeshBorder;
	}
	EXPECT_EQ(legacyMultiMaterial, 0u);
	EXPECT_GT(legacyLocked, 0u);
	for (const StaticMeshMeshlet& meshlet : legacy.meshlets)
	{
		EXPECT_FALSE(MeshletIsMultiMaterial(meshlet));
	}
	// どちらも水密(グループの外周が簡約の前後で一致)。
	EXPECT_EQ(CountDagGroupsWithBoundaryMismatch(whole), 0u);
	EXPECT_EQ(CountDagGroupsWithBoundaryMismatch(legacy), 0u);
}

// 集合体(植生)と QEM opt-in は従来経路(K8): サブメッシュごとの DAG で、多材質クラスタを作らない。
TEST(MeshletCookTest, AggregateAndQuadricKeepLegacySubmeshDag)
{
	for (const bool aggregate : { true, false })
	{
		SCOPED_TRACE(aggregate ? "aggregate" : "quadric");
		RenderMeshData mesh{ MakeGridMesh(32, 32, 1.5f) };
		MeshletBuildOptions options{};
		options.aggregateGeometry = aggregate;
		options.quadricSimplify = !aggregate;
		BuildMeshlets(mesh, options);
		ASSERT_FALSE(mesh.meshlets.empty());
		for (const StaticMeshMeshlet& meshlet : mesh.meshlets)
		{
			EXPECT_FALSE(MeshletIsMultiMaterial(meshlet));
			EXPECT_TRUE(SlotOf(meshlet) == 0 || SlotOf(meshlet) == 3);
		}
	}
}

// 範囲表の検査(F4。読み手が使う関数そのもの): 正しい cook は通り、壊した表・範囲外の slot・範囲数の印・区画の外を拒む。
TEST(MeshletCookTest, MaterialTableValidationRejectsBrokenTables)
{
	RenderMeshData mesh{ MakeGridMesh(32, 32) };
	BuildMeshlets(mesh);
	uint32_t multi{ UINT32_MAX };
	for (uint32_t m = 0; m < mesh.meshlets.size() && multi == UINT32_MAX; ++m)
	{
		multi = MeshletIsMultiMaterial(mesh.meshlets[m]) ? m : UINT32_MAX;
	}
	ASSERT_NE(multi, UINT32_MAX) << "前提: 多材質クラスタがある";
	const auto validate = [](const std::vector<StaticMeshMeshlet>& headers, const std::vector<uint32_t>& words, const uint32_t maxSlot)
	{
		return ValidateMeshletMaterialTables(Span<const StaticMeshMeshlet>{ headers.data(), headers.size() },
			Span<const uint32_t>{ words.data(), words.size() }, 0, maxSlot, nullptr);
	};
	EXPECT_TRUE(validate(mesh.meshlets, mesh.meshletTriangles, 3));
	const StaticMeshMeshlet& header{ mesh.meshlets[multi] };
	const uint32_t table{ header.triangleOffset + TriCountOf(header) };
	const auto withWord = [&](const uint32_t r, const uint32_t word)
	{
		std::vector<uint32_t> words{ mesh.meshletTriangles };
		words[table + r] = word;
		return words;
	};
	const MeshletMaterialRange first{ UnpackMeshletMaterialRange(mesh.meshletTriangles[table]) };
	const MeshletMaterialRange second{ UnpackMeshletMaterialRange(mesh.meshletTriangles[table + 1]) };
	EXPECT_FALSE(validate(mesh.meshlets, mesh.meshletTriangles, 2)) << "slot > maxSlot を通した";
	EXPECT_FALSE(validate(mesh.meshlets, withWord(0, PackMeshletMaterialRange({ first.slot, 1, first.triangleCount })), 3)) << "先頭が 0 でない";
	EXPECT_FALSE(validate(mesh.meshlets, withWord(0, PackMeshletMaterialRange({ first.slot, 0, first.triangleCount + 1 })), 3)) << "Σ が合わない";
	EXPECT_FALSE(validate(mesh.meshlets, withWord(1, PackMeshletMaterialRange({ first.slot, second.firstTriangle, second.triangleCount })), 3))
		<< "slot が昇順でない";
	std::vector<StaticMeshMeshlet> headers{ mesh.meshlets };
	headers[multi].counts = (headers[multi].counts & 0xFFFFu) | ((kMeshletMultiMaterialTag | 65u) << 16);
	EXPECT_FALSE(validate(headers, mesh.meshletTriangles, 3)) << "範囲数 65 を通した";
	headers[multi].counts = (mesh.meshlets[multi].counts & 0xFFFFu) | ((kMeshletMultiMaterialTag | 1u) << 16);
	EXPECT_FALSE(validate(headers, mesh.meshletTriangles, 3)) << "範囲数 1 の印を通した";
	headers = mesh.meshlets;
	headers[0].counts = (headers[0].counts & 0xFFFFu) | (4u << 16);
	EXPECT_FALSE(validate(headers, mesh.meshletTriangles, 3)) << "単一材質の slot > maxSlot を通した";
	headers = mesh.meshlets;
	headers[multi].triangleOffset = static_cast<uint32_t>(mesh.meshletTriangles.size()) - TriCountOf(header);
	EXPECT_FALSE(validate(headers, mesh.meshletTriangles, 3)) << "区画の外の表を通した";
}

// MeshletCookQuality.md §96(SN): UV の島の中の法線の割れ(同じ位置・同じ UV で法線だけ違う)は平均して溶接し、
// UV の継ぎ目(UV が違う)の複製は残す。三角形は失わない。
TEST(MeshletCookTest, SoftNormalsWithinChartsWeldsOnlyNormalSplits)
{
	constexpr uint32_t kCells{ 16 };
	constexpr float kTilt{ 0.3f };
	RenderMeshData mesh{ MakeGridMesh(kCells, kCells) };
	for (StaticMeshVertex& vertex : mesh.vertices)
	{
		vertex.tangent[0] = 1.0f; // +X の接線(法線 +Y と直交)。平均した法線が傾いたら直交し直されるのを見る
		vertex.tangent[3] = 1.0f;
	}
	const auto vertexAt{ [&](uint32_t x, uint32_t z) { return z * (kCells + 1) + x; } };
	// 列 x = 4 を法線だけの割れ(右側の三角形は複製を使い、複製の法線だけを +X へ傾ける = 平均は非対称に傾く)、
	// 列 x = 12 を UV の継ぎ目(複製の UV をずらす)にする。
	const auto splitColumn{ [&](const uint32_t column, const bool uvSeam)
	{
		std::vector<uint32_t> duplicateOf(mesh.vertices.size(), UINT32_MAX);
		for (uint32_t z = 0; z <= kCells; ++z)
		{
			const uint32_t original{ vertexAt(column, z) };
			StaticMeshVertex duplicate{ mesh.vertices[original] };
			const float length{ std::sqrt(1.0f + kTilt * kTilt) };
			duplicate.normal[0] = kTilt / length;
			duplicate.normal[1] = 1.0f / length;
			if (uvSeam)
			{
				duplicate.uv[0] += 0.5f;
			}
			duplicateOf[original] = static_cast<uint32_t>(mesh.vertices.size());
			mesh.vertices.push_back(duplicate);
		}
		for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
		{
			float centerX{ 0.0f };
			for (uint32_t k = 0; k < 3; ++k)
			{
				centerX += mesh.vertices[mesh.indices[i + k]].position[0] / 3.0f;
			}
			if (centerX > static_cast<float>(column))
			{
				for (uint32_t k = 0; k < 3; ++k)
				{
					const uint32_t index{ mesh.indices[i + k] };
					if (index < duplicateOf.size() && duplicateOf[index] != UINT32_MAX)
					{
						mesh.indices[i + k] = duplicateOf[index];
					}
				}
			}
		}
	} };
	splitColumn(4, false);
	splitColumn(12, true);
	const size_t verticesBefore{ mesh.vertices.size() };
	const size_t indicesBefore{ mesh.indices.size() };
	ASSERT_EQ(verticesBefore, static_cast<size_t>((kCells + 1) * (kCells + 1) + 2 * (kCells + 1)));

	MeshletBuildOptions options{};
	ASSERT_TRUE(ApplyMeshletBuildVariant(options, "SN"));
	BuildMeshlets(mesh, options);

	// 法線だけの割れの複製(kCells + 1 個)だけが消え、UV の継ぎ目の複製は残る。
	EXPECT_EQ(mesh.vertices.size(), verticesBefore - (kCells + 1));
	EXPECT_EQ(mesh.indices.size(), indicesBefore);
	ASSERT_FALSE(mesh.meshletLods.empty());
	// 期待する平均の法線 = normalize((0,1,0) + (kTilt,1,0)/L)。接線はそれと直交し直して単位長。
	const float tiltLength{ std::sqrt(1.0f + kTilt * kTilt) };
	float expected[3]{ kTilt / tiltLength, 1.0f + 1.0f / tiltLength, 0.0f };
	const float expectedLength{ std::sqrt(expected[0] * expected[0] + expected[1] * expected[1]) };
	expected[0] /= expectedLength;
	expected[1] /= expectedLength;
	size_t seamPairs{ 0 };
	size_t weldedChecked{ 0 };
	for (const StaticMeshVertex& vertex : mesh.vertices)
	{
		if (vertex.position[0] == 4.0f)
		{
			++weldedChecked;
			EXPECT_NEAR(vertex.normal[0], expected[0], 1e-5f);
			EXPECT_NEAR(vertex.normal[1], expected[1], 1e-5f);
			const float dot{ vertex.tangent[0] * vertex.normal[0] + vertex.tangent[1] * vertex.normal[1] + vertex.tangent[2] * vertex.normal[2] };
			EXPECT_NEAR(dot, 0.0f, 1e-5f); // 接線は新しい法線と直交し直されている(元の +X のままなら dot = expected[0] ≠ 0)
			EXPECT_NEAR(std::sqrt(vertex.tangent[0] * vertex.tangent[0] + vertex.tangent[1] * vertex.tangent[1] + vertex.tangent[2] * vertex.tangent[2]), 1.0f, 1e-5f);
			EXPECT_FLOAT_EQ(vertex.tangent[3], 1.0f);
		}
		if (vertex.position[0] == 12.0f)
		{
			++seamPairs;
			// 継ぎ目の側は元の法線のまま(元 = 真上 / 複製 = +X へ傾き)。接線も触らない。
			const bool isDuplicate{ vertex.uv[0] > 1.0f };
			EXPECT_NEAR(vertex.normal[0], isDuplicate ? kTilt / tiltLength : 0.0f, 1e-6f);
			EXPECT_FLOAT_EQ(vertex.tangent[0], 1.0f);
		}
	}
	EXPECT_EQ(weldedChecked, static_cast<size_t>(kCells + 1));
	EXPECT_EQ(seamPairs, static_cast<size_t>(2 * (kCells + 1)));
}

TEST(MeshletCookTest, BoundsContainTriangles)
{
	RenderMeshData mesh{ MakeGridMesh(24, 24) };
	BuildMeshlets(mesh);
	ASSERT_FALSE(mesh.meshlets.empty());

	for (const StaticMeshMeshlet& meshlet : mesh.meshlets)
	{
		const float radiusSq{ (meshlet.radius + 1e-3f) * (meshlet.radius + 1e-3f) };
		for (const std::array<uint32_t, 3>& triangle : ExpandTriangles(mesh, meshlet))
		{
			for (const uint32_t vertexIndex : triangle)
			{
				const StaticMeshVertex& v{ mesh.vertices[vertexIndex] };
				const float dx{ v.position[0] - meshlet.center[0] };
				const float dy{ v.position[1] - meshlet.center[1] };
				const float dz{ v.position[2] - meshlet.center[2] };
				EXPECT_LE(dx * dx + dy * dy + dz * dz, radiusSq);
			}
		}
	}
}

TEST(MeshletCookTest, DagAppendsCoarserClustersAfterLod0)
{
	// クラスタ LOD DAG: 先頭に LOD0(全細)を連結 → その後に粗レベルのクラスタを追記する。
	// meshletLods[0] = LOD0 単一エントリ(Stage A の runtime 互換)。cullInfo は meshlets と同数の並列。
	RenderMeshData mesh{ MakeGridMesh(64, 64, /*amplitude*/ 2.0f) };
	BuildMeshlets(mesh);
	ASSERT_FALSE(mesh.meshlets.empty());
	ASSERT_EQ(mesh.meshletLods.size(), 1u);              // LOD0 単一エントリ
	EXPECT_EQ(mesh.meshletLods[0].meshletOffset, 0u);
	const uint32_t lod0Count{ mesh.meshletLods[0].meshletCount };
	EXPECT_GT(mesh.meshlets.size(), lod0Count);          // 粗レベルが追記されている(DAG が成立)
	ASSERT_EQ(mesh.meshletCullInfo.size(), mesh.meshlets.size()); // 並列配列

	// LOD0 クラスタは誤差 0。粗レベルには誤差 > 0 のクラスタがある。
	for (uint32_t m = 0; m < lod0Count; ++m)
	{
		EXPECT_FLOAT_EQ(mesh.meshletCullInfo[m].lodError, 0.0f);
	}
	bool anyCoarseError{ false };
	for (size_t m = lod0Count; m < mesh.meshletCullInfo.size(); ++m)
	{
		anyCoarseError = anyCoarseError || (mesh.meshletCullInfo[m].lodError > 0.0f);
	}
	EXPECT_TRUE(anyCoarseError) << "起伏付きグリッドなのに粗レベルの誤差が全部 0";
}

TEST(MeshletCookTest, DagErrorIsMonotonicAndHasRoots)
{
	// DAG 単調性: どのクラスタも parentError >= lodError(親は粗い ⇒ 誤差が大きい)。runtime の cut
	// (self<=T && parent>T)がレベルを一意に選べる前提。少なくとも 1 個は root(parentError=FLT_MAX)。
	RenderMeshData mesh{ MakeGridMesh(64, 64, /*amplitude*/ 2.0f) };
	BuildMeshlets(mesh);
	ASSERT_FALSE(mesh.meshletCullInfo.empty());

	bool anyRoot{ false };
	for (const MeshletCullInfo& info : mesh.meshletCullInfo)
	{
		EXPECT_GE(info.lodError, 0.0f);
		EXPECT_GE(info.parentError, info.lodError) << "親グループの誤差が子より小さい(単調性違反)";
		if (info.parentError == FLT_MAX)
		{
			anyRoot = true;
		}
		else
		{
			// **包含球の単調性**: 親グループ球は子の LOD 球を包含する(|parentCenter-lodCenter| + lodRadius
			// <= parentRadius)。これが破れると投影誤差の単調性(全カメラ位置で proj(parent) >= proj(self))が
			// 保証されず、runtime cut が複数レベルで同時成立=二重描画が起きうる。
			const float dx{ info.parentCenter[0] - info.lodCenter[0] };
			const float dy{ info.parentCenter[1] - info.lodCenter[1] };
			const float dz{ info.parentCenter[2] - info.lodCenter[2] };
			const float centerDistance{ std::sqrt(dx * dx + dy * dy + dz * dz) };
			EXPECT_LE(centerDistance + info.lodRadius, info.parentRadius * 1.001f + 1e-4f)
				<< "親グループ球が子の LOD 球を包含していない(cut の一意性違反)";
		}
		EXPECT_GE(info.lodRadius, 0.0f);
	}
	EXPECT_TRUE(anyRoot) << "最粗(root=parentError FLT_MAX)クラスタが 1 個も無い";
}

TEST(MeshletCookTest, LevelErrorGrowthScalesByLevelAndStaysMonotonic)
{
	// MeshletCookQuality.md §105: LD<k> は段 L のグループの誤差に (1 + k)^(L + 1) を掛けるだけ(形・頂点・クラスタは同じ)。親 ≥ 子は保つ。
	RenderMeshData base{ MakeGridMesh(64, 64, 2.0f) };
	BuildMeshlets(base);
	RenderMeshData scaled{ MakeGridMesh(64, 64, 2.0f) };
	MeshletBuildOptions options{};
	options.levelErrorGrowth = 0.5f;
	BuildMeshlets(scaled, options);
	ASSERT_EQ(scaled.meshlets.size(), base.meshlets.size());
	ASSERT_EQ(scaled.dagGroups.size(), base.dagGroups.size());
	ASSERT_FALSE(scaled.dagGroups.empty());
	bool anyScaled{ false };
	for (size_t g = 0; g < base.dagGroups.size(); ++g)
	{
		const float factor{ std::pow(1.5f, static_cast<float>(base.dagGroups[g].level + 1)) };
		EXPECT_NEAR(scaled.dagGroups[g].error, base.dagGroups[g].error * factor, base.dagGroups[g].error * factor * 1e-5f + 1e-7f);
		for (const uint32_t generated : base.dagGroups[g].generated)
		{
			EXPECT_NEAR(scaled.meshletCullInfo[generated].lodError, base.meshletCullInfo[generated].lodError * factor,
				base.meshletCullInfo[generated].lodError * factor * 1e-5f + 1e-7f);
			anyScaled = anyScaled || base.dagGroups[g].level > 0;
		}
		for (const uint32_t member : base.dagGroups[g].members)
		{
			EXPECT_NEAR(scaled.meshletCullInfo[member].parentError, base.meshletCullInfo[member].parentError * factor,
				base.meshletCullInfo[member].parentError * factor * 1e-5f + 1e-7f);
		}
	}
	EXPECT_TRUE(anyScaled) << "段 1 以上のグループが無い(係数が段で変わることを確かめられない)";
	for (size_t m = 0; m < scaled.meshletCullInfo.size(); ++m)
	{
		const MeshletCullInfo& info{ scaled.meshletCullInfo[m] };
		EXPECT_GE(info.parentError, info.lodError) << "LD で誤差が単調でなくなった";
		EXPECT_EQ(info.parentError == FLT_MAX, base.meshletCullInfo[m].parentError == FLT_MAX) << "根が変わった";
		EXPECT_FLOAT_EQ(info.lodRadius, base.meshletCullInfo[m].lodRadius) << "誤差球が変わった";
	}
}

TEST(MeshletCookTest, MemorylessLazyRequeueKeepsDagValidAndReachesTargets)
{
	// MeshletCookQuality.md §112.2: HLZ(輪の候補を積み直さない)でも DAG は単調で、段ごとの目標(入力の 1/2)に届く。面のキャッシュ(§112)は結果を変えない。
	const auto build = [](const char* const variant)
	{
		RenderMeshData mesh{ MakeGridMesh(64, 64, 2.0f) };
		MeshletBuildOptions options{};
		std::string_view rest{ variant };
		while (!rest.empty())
		{
			const size_t plus{ rest.find('+') };
			EXPECT_TRUE(ApplyMeshletBuildVariantToken(options, rest.substr(0, plus)));
			rest = plus == std::string_view::npos ? std::string_view{} : rest.substr(plus + 1);
		}
		MeshletBuildDiagnostics diagnostics{};
		options.diagnostics = &diagnostics;
		BuildMeshlets(mesh, options);
		return std::pair{ std::move(mesh), diagnostics };
	};
	const auto [cached, cachedDiag]{ build("H+HWD+HA0+HM") };
	const auto [uncached, uncachedDiag]{ build("H+HWD+HA0+HM+HNC") };
	ASSERT_EQ(cached.meshlets.size(), uncached.meshlets.size()) << "面のキャッシュで結果が変わった";
	for (size_t m = 0; m < cached.meshletCullInfo.size(); ++m)
	{
		EXPECT_FLOAT_EQ(cached.meshletCullInfo[m].lodError, uncached.meshletCullInfo[m].lodError) << "面のキャッシュで誤差が変わった";
	}
	const auto [lazy, lazyDiag]{ build("H+HWD+HA0+HM+HLZ") };
	ASSERT_FALSE(lazy.meshletCullInfo.empty());
	for (const MeshletCullInfo& info : lazy.meshletCullInfo)
	{
		EXPECT_GE(info.parentError, info.lodError) << "HLZ で誤差が単調でない";
	}
	uint64_t input{ 0 }, final{ 0 };
	for (const MeshletBuildLevelDiagnostics& level : lazyDiag.levels)
	{
		input += level.inputTriangles;
		final += level.finalTriangles;
	}
	ASSERT_GT(input, 0u);
	EXPECT_LE(static_cast<double>(final), 0.55 * static_cast<double>(input)) << "HLZ で段の目標(1/2)に届いていない";
	EXPECT_LE(lazy.meshlets.size(), cached.meshlets.size() * 11 / 10) << "HLZ でクラスタ数が 1 割以上増えた";
}

TEST(MeshletCookTest, AssetFileStripRenderDataKeepsPhysicsAndPolicy)
{
	// Collision.md D2/D3: 凸包点列は物理 bulk(描画と独立)、strip 済み product は描画無し・物理あり。
	RenderMeshData mesh{ MakeGridMesh(8, 8, 1.0f) };
	BuildMeshlets(mesh);
	mesh.collisionHulls = { CollisionHullRange{ 0, 4 }, CollisionHullRange{ 4, 5 } };
	mesh.collisionHullPoints.resize(9);
	for (size_t i = 0; i < mesh.collisionHullPoints.size(); ++i)
	{
		mesh.collisionHullPoints[i] = CollisionHullPoint{ float(i), float(i) * 2.0f, float(i) * 3.0f };
	}
	mesh.collisionFlags = kCollisionFlagUseComplexAsSimple;
	BuildComplexCollision(mesh);
	mesh.collisionDefault = static_cast<uint32_t>(CollisionDefaultPolicy::Simple);
	const uint64_t hash{ ComputeCollisionHash(mesh) };
	ASSERT_NE(hash, 0u);

	const zen::test::TempDirectory scratch{ "ZenMeshletCookTest_strip" };
	const std::filesystem::path file{
		scratch / "ZenMeshletCookTest_strip.znasset" };
	// 通常書き出し: 描画あり + 物理あり。ハッシュ/方針が往復する。
	ASSERT_TRUE(WriteMeshAssetFile(file.u8string().c_str(), Guid::Generate(), mesh));
	{
		LoadedRenderMesh loaded{};
		ASSERT_TRUE(ReadMeshAssetFile(file.u8string().c_str(), loaded));
		EXPECT_TRUE(loaded.view.hasRenderData);
		EXPECT_TRUE(loaded.renderResident);
		EXPECT_TRUE(loaded.physicsResident);
		EXPECT_EQ(loaded.view.vertices.size(), mesh.vertices.size());
		EXPECT_EQ(loaded.view.collisionHullPoints.size(), 9u);
		EXPECT_EQ(loaded.view.collisionHash, hash);
		EXPECT_EQ(loaded.view.collisionDefault, static_cast<uint32_t>(CollisionDefaultPolicy::Simple));
		EXPECT_TRUE(loaded.view.hasHullPoints);
		EXPECT_TRUE(loaded.view.hasComplexCollision);
		// 物理 evict は描画 span に触れない / 描画 evict は物理 span に触れない。
		loaded.EvictPhysicsBulk();
		EXPECT_FALSE(loaded.physicsResident);
		EXPECT_TRUE(loaded.view.collisionHullPoints.empty());
		EXPECT_TRUE(loaded.view.complexPositions.empty());
		EXPECT_EQ(loaded.view.collisionHulls.size(), 2u); // ハル表は payload
		EXPECT_EQ(loaded.view.vertices.size(), mesh.vertices.size());
		EXPECT_TRUE(loaded.view.hasHullPoints); // 「あった」ことは残る
		loaded.EvictRenderBulk();
		EXPECT_FALSE(loaded.renderResident);
		EXPECT_TRUE(loaded.view.vertices.empty());
	}
	// strip 書き出し: 描画 bulk 無し。bounds/subMeshes/物理は残る。
	ASSERT_TRUE(WriteMeshAssetFile(file.u8string().c_str(), Guid::Generate(), mesh,
		MeshWriteOptions{ .stripRenderData = true }));
	{
		LoadedRenderMesh loaded{};
		ASSERT_TRUE(ReadMeshAssetFile(file.u8string().c_str(), loaded));
		EXPECT_FALSE(loaded.view.hasRenderData);
		EXPECT_FALSE(loaded.renderResident);
		EXPECT_TRUE(loaded.physicsResident);
		EXPECT_TRUE(loaded.view.vertices.empty());
		EXPECT_TRUE(loaded.view.indices.empty());
		EXPECT_TRUE(loaded.view.meshlets.empty());
		EXPECT_TRUE(loaded.view.meshletLods.empty());
		EXPECT_EQ(loaded.view.subMeshes.size(), mesh.subMeshes.size());
		EXPECT_EQ(loaded.view.collisionHullPoints.size(), 9u);
		EXPECT_EQ(loaded.view.complexIndices.size(), mesh.complexIndices.size());
		EXPECT_EQ(loaded.view.collisionHash, hash); // strip は描画だけ = 物理ハッシュ不変
		EXPECT_NEAR(loaded.view.boundsMax.GetX(), mesh.boundsMax.GetX(), 1e-6f);
	}
	std::filesystem::remove(file);
}

TEST(MeshletCookTest, AssetFileV3RoundTripsMeshletsAndCullInfo)
{
	RenderMeshData mesh{ MakeGridMesh(16, 16, /*amplitude*/ 2.0f) };
	BuildMeshlets(mesh);
	ASSERT_FALSE(mesh.meshlets.empty());
	ASSERT_EQ(mesh.meshletCullInfo.size(), mesh.meshlets.size());
	// simple コリジョン凸包(payload 内 span)もラウンドトリップ対象に含める。
	mesh.collisionHulls = { CollisionHullRange{ 0, 4 }, CollisionHullRange{ 4, 5 } };
	mesh.collisionHullPoints.resize(9);
	for (size_t i = 0; i < mesh.collisionHullPoints.size(); ++i)
	{
		mesh.collisionHullPoints[i] = CollisionHullPoint{ float(i), float(i) * 2.0f, float(i) * 3.0f };
	}

	const zen::test::TempDirectory scratch{ "ZenMeshletCookTest_v3" };
	const std::filesystem::path file{
		scratch / "ZenMeshletCookTest_v3.znasset" };
	ASSERT_TRUE(WriteMeshAssetFile(
		file.u8string().c_str(), Guid::Generate(), mesh));

	RenderMeshData loaded{};
	ASSERT_TRUE(ReadMeshAssetFile(file.u8string().c_str(), loaded));
	std::filesystem::remove(file);

	ASSERT_EQ(loaded.vertices.size(), mesh.vertices.size());
	ASSERT_EQ(loaded.indices, mesh.indices);
	ASSERT_EQ(loaded.meshlets.size(), mesh.meshlets.size());
	EXPECT_EQ(0, std::memcmp(loaded.meshlets.data(), mesh.meshlets.data(),
		mesh.meshlets.size() * sizeof(StaticMeshMeshlet)));
	EXPECT_EQ(loaded.meshletVertices, mesh.meshletVertices);
	EXPECT_EQ(loaded.meshletTriangles, mesh.meshletTriangles);
	ASSERT_EQ(loaded.meshletLods.size(), mesh.meshletLods.size());
	for (size_t i = 0; i < mesh.meshletLods.size(); ++i)
	{
		EXPECT_EQ(loaded.meshletLods[i].meshletOffset, mesh.meshletLods[i].meshletOffset);
		EXPECT_EQ(loaded.meshletLods[i].meshletCount, mesh.meshletLods[i].meshletCount);
		EXPECT_FLOAT_EQ(loaded.meshletLods[i].error, mesh.meshletLods[i].error);
	}
	// v3: DAG カル専用配列も bit 一致でラウンドトリップ。
	ASSERT_EQ(loaded.meshletCullInfo.size(), mesh.meshletCullInfo.size());
	EXPECT_EQ(0, std::memcmp(loaded.meshletCullInfo.data(), mesh.meshletCullInfo.data(),
		mesh.meshletCullInfo.size() * sizeof(MeshletCullInfo)));
	// simple コリジョン凸包(範囲テーブル+点列)も bit 一致。
	ASSERT_EQ(loaded.collisionHulls.size(), mesh.collisionHulls.size());
	EXPECT_EQ(0, std::memcmp(loaded.collisionHulls.data(), mesh.collisionHulls.data(),
		mesh.collisionHulls.size() * sizeof(CollisionHullRange)));
	ASSERT_EQ(loaded.collisionHullPoints.size(), mesh.collisionHullPoints.size());
	EXPECT_EQ(0, std::memcmp(loaded.collisionHullPoints.data(), mesh.collisionHullPoints.data(),
		mesh.collisionHullPoints.size() * sizeof(CollisionHullPoint)));
}

// (旧 v1 レガシー読みテストは削除: AssetSystemV2 N5 で payload は product blob 一本化。
//  旧形式は ProductVersion 不一致で Open 失敗 = 元ソースから再 import が正)。

// DAG 品質メトリクス: 128v/128t 化+位置 remap グルーピング(UV シーム同一視)で、密メッシュの DAG が
// 「収束し(root が少ない)・粗クラスタが十分積まれ・微小クラスタが出ない」ことを実測で主張する
// (METIS 導入要否の判定軸 = Bevy 0.15/0.16)。起伏付き 64x64 グリッド(8192 三角形・2 サブメッシュ)。
// 重み付きグループ化(Docs/Design/MeshletCookQuality.md §11): 重みを渡さず共有の切り捨ても無ければ meshopt_partitionClusters と同じ結果
// (位置あり / 位置なしの両方)。アルゴリズムを写し間違えていないことの検査。
TEST(MeshletCookTest, WeightedPartitionMatchesMeshoptimizerWithoutWeights)
{
	RenderMeshData mesh{ MakeGridMesh(48, 48, 1.5f) };
	BuildMeshlets(mesh);
	ASSERT_FALSE(mesh.meshletLods.empty());
	const StaticMeshMeshletLod& lod0{ mesh.meshletLods[0] };
	ASSERT_GT(lod0.meshletCount, 16u) << "前提: クラスタが十分ある";
	std::vector<uint32_t> clusterIndices{};
	std::vector<uint32_t> clusterIndexCounts{};
	for (uint32_t m = lod0.meshletOffset; m < lod0.meshletOffset + lod0.meshletCount; ++m)
	{
		const std::vector<std::array<uint32_t, 3>> triangles{ ExpandTriangles(mesh, mesh.meshlets[m]) };
		for (const std::array<uint32_t, 3>& t : triangles)
		{
			clusterIndices.insert(clusterIndices.end(), t.begin(), t.end());
		}
		clusterIndexCounts.push_back(static_cast<uint32_t>(triangles.size() * 3));
	}
	for (const bool withPositions : { true, false })
	{
		const float* positions{ withPositions ? mesh.vertices[0].position : nullptr };
		std::vector<uint32_t> expected(lod0.meshletCount);
		const size_t expectedCount{ meshopt_partitionClusters(expected.data(), clusterIndices.data(), clusterIndices.size(),
			clusterIndexCounts.data(), lod0.meshletCount, positions, mesh.vertices.size(), sizeof(StaticMeshVertex), 8) };
		std::vector<uint32_t> actual(lod0.meshletCount);
		const size_t actualCount{ PartitionClustersWeighted(actual.data(), ClusterPartitionInput{
			.clusterIndices = clusterIndices.data(),
			.totalIndexCount = clusterIndices.size(),
			.clusterIndexCounts = clusterIndexCounts.data(),
			.clusterCount = lod0.meshletCount,
			.vertexPositions = positions,
			.vertexCount = mesh.vertices.size(),
			.vertexPositionsStride = sizeof(StaticMeshVertex),
			.vertexWeights = nullptr,
			.minSharedVertices = 0,
			.targetPartitionSize = 8 }) };
		EXPECT_EQ(actualCount, expectedCount) << "位置" << (withPositions ? "あり" : "なし");
		EXPECT_EQ(actual, expected) << "位置" << (withPositions ? "あり" : "なし");
		EXPECT_GT(expectedCount, 1u) << "前提: 複数のグループに分かれる";
	}
}

namespace
{
	// 格子のグラフ(w × h の節、4 近傍、辺の重み 1)。重心 = 格子の座標。
	[[nodiscard]] PartitionGraph MakeLatticeGraph(const uint32_t w, const uint32_t h)
	{
		PartitionGraph graph{};
		graph.offsets.push_back(0);
		for (uint32_t y = 0; y < h; ++y)
		{
			for (uint32_t x = 0; x < w; ++x)
			{
				const auto link = [&](const uint32_t nx, const uint32_t ny)
				{
					graph.neighbors.push_back(ny * w + nx);
					graph.edgeWeights.push_back(1);
				};
				if (x > 0) { link(x - 1, y); }
				if (x + 1 < w) { link(x + 1, y); }
				if (y > 0) { link(x, y - 1); }
				if (y + 1 < h) { link(x, y + 1); }
				graph.offsets.push_back(static_cast<uint32_t>(graph.neighbors.size()));
				graph.nodeWeights.push_back(1);
				graph.centroids.insert(graph.centroids.end(), { static_cast<float>(x), static_cast<float>(y), 0.0f });
			}
		}
		return graph;
	}

	// 別のクラスタの三角形と共有する辺(頂点 index の組)の数。triangleCluster = 三角形ごとのクラスタ番号、triangles = 三角形の頂点。
	[[nodiscard]] uint64_t CountSharedClusterEdges(const std::vector<std::array<uint32_t, 3>>& triangles, const std::vector<uint32_t>& triangleCluster)
	{
		std::map<std::pair<uint32_t, uint32_t>, std::set<uint32_t>> owners{};
		for (size_t t = 0; t < triangles.size(); ++t)
		{
			for (uint32_t c = 0; c < 3; ++c)
			{
				const uint32_t a{ triangles[t][c] };
				const uint32_t b{ triangles[t][(c + 1) % 3] };
				owners[{ std::min(a, b), std::max(a, b) }].insert(triangleCluster[t]);
			}
		}
		uint64_t shared{ 0 };
		for (const auto& [edge, clusters] : owners)
		{
			shared += clusters.size() > 1 ? clusters.size() - 1 : 0;
		}
		return shared;
	}
}

// §53 二分割(純関数): 格子 16 × 16 を左 128 ± 4 で分けると、範囲に入り、切った辺は直線の 16 に近い。決定的で、両側とも空でない。
// 連結でない節(辺なし)だけのグラフでも範囲に入る。
TEST(MeshletCookTest, GraphBisectRespectsWindowAndCutsLattice)
{
	const PartitionGraph lattice{ MakeLatticeGraph(16, 16) };
	const std::vector<uint8_t> side{ BisectGraph(lattice, 124, 132) };
	ASSERT_EQ(side.size(), 256u);
	const size_t left{ static_cast<size_t>(std::count(side.begin(), side.end(), uint8_t{ 0 })) };
	const uint64_t cut{ CutWeight(lattice, side) };
	std::printf("[graphcut] 格子 16x16: 左 %zu 切った辺 %" PRIu64 "\n", left, cut);
	EXPECT_GE(left, 124u);
	EXPECT_LE(left, 132u);
	EXPECT_LE(cut, 20u) << "切った辺が直線(16)から遠い";
	EXPECT_EQ(BisectGraph(lattice, 124, 132), side) << "決定的でない";

	PartitionGraph scattered{};
	scattered.offsets.assign(101, 0);
	for (uint32_t i = 0; i < 100; ++i)
	{
		scattered.nodeWeights.push_back(1);
		scattered.centroids.insert(scattered.centroids.end(), { static_cast<float>((i * 37) % 100), 0.0f, 0.0f });
	}
	const std::vector<uint8_t> scatteredSide{ BisectGraph(scattered, 50, 50) };
	EXPECT_EQ(std::count(scatteredSide.begin(), scatteredSide.end(), uint8_t{ 0 }), 50);
}

// §100 METIS の経路: 2 分割(METIS_PartGraphRecursive)は自前と同じ契約(範囲・切った辺・決定的・両側非空)。k-way(METIS_PartGraphKway)は
// 格子 32 × 32 を 8 個ずつ 128 塊に分け、全節に塊が付き、塊は上限以下で、切った辺は再帰二分割(Own)以下か同程度。METIS の無いビルドでは skip。
TEST(MeshletCookTest, MetisBackendBisectsAndPartitionsKway)
{
	if (!IsMetisAvailable())
	{
		GTEST_SKIP() << "ZEN_WITH_METIS の無いビルド";
	}
	const PartitionGraph lattice{ MakeLatticeGraph(16, 16) };
	const std::vector<uint8_t> side{ BisectGraph(lattice, 124, 132, GraphPartitionBackend::Metis) };
	ASSERT_EQ(side.size(), 256u);
	const size_t left{ static_cast<size_t>(std::count(side.begin(), side.end(), uint8_t{ 0 })) };
	const uint64_t cut{ CutWeight(lattice, side) };
	std::printf("[metis] 格子 16x16 の 2 分割: 左 %zu 切った辺 %" PRIu64 "(自前 %" PRIu64 ")\n", left, cut, CutWeight(lattice, BisectGraph(lattice, 124, 132)));
	EXPECT_GE(left, 124u);
	EXPECT_LE(left, 132u);
	EXPECT_LE(cut, 20u) << "切った辺が直線(16)から遠い";
	EXPECT_EQ(BisectGraph(lattice, 124, 132, GraphPartitionBackend::Metis), side) << "決定的でない";

	const PartitionGraph big{ MakeLatticeGraph(32, 32) };
	const auto cutOf = [&](const std::vector<uint32_t>& part)
	{
		uint64_t total{ 0 };
		for (uint32_t u = 0; u < big.NodeCount(); ++u)
		{
			for (uint32_t e = big.offsets[u]; e < big.offsets[u + 1]; ++e)
			{
				const uint32_t v{ big.neighbors[e] };
				total += (v > u && part[u] != part[v]) ? big.edgeWeights[e] : 0u;
			}
		}
		return total;
	};
	uint32_t kwayCount{ 0 }, ownCount{ 0 };
	const std::vector<uint32_t> kway{ PartitionGraphKway(big, 128, 10, kwayCount) };
	const std::vector<uint32_t> own{ PartitionGraphRecursive(big, 128, 10, ownCount) };
	ASSERT_EQ(kway.size(), 1024u);
	std::vector<uint32_t> sizes(kwayCount, 0);
	for (const uint32_t p : kway)
	{
		ASSERT_LT(p, kwayCount);
		++sizes[p];
	}
	const uint32_t largest{ *std::max_element(sizes.begin(), sizes.end()) };
	std::printf("[metis] 格子 32x32 の k-way: 塊 %u(自前 %u)最大 %u 節 切った辺 %" PRIu64 "(自前 %" PRIu64 ")\n", kwayCount, ownCount, largest, cutOf(kway), cutOf(own));
	EXPECT_LE(largest, 10u) << "塊が上限を超えた";
	EXPECT_GE(kwayCount, 103u) << "塊が少なすぎる(1024 / 10)";
	EXPECT_LE(cutOf(kway), cutOf(own) * 12 / 10) << "k-way の切った辺が再帰二分割の 1.2 倍を超える";
	EXPECT_EQ(PartitionGraphKway(big, 128, 10, kwayCount), kway) << "決定的でない";
}

// §53 初期クラスタ化: 全三角形をちょうど 1 回ずつ含み(巡回順も保つ)、各クラスタは 128 三角形・128 頂点以内。別のクラスタと共有する辺は
// 貪欲な meshopt_buildMeshlets より少ない(境界の辺の最小化が効いている)。
TEST(MeshletCookTest, GraphCutClustersCoverTrianglesAndCutFewerEdges)
{
	const RenderMeshData mesh{ MakeGridMesh(64, 64, 1.5f) };
	for (const float fill : { 0.9f, 0.95f, 1.0f })
	{
		GraphCutClusterSettings settings{};
		settings.fillTarget = fill;
		const GraphCutClusters sweep{ BuildGraphCutClusters(mesh.indices, mesh.vertices[0].position, sizeof(StaticMeshVertex), mesh.vertices.size(), settings) };
		std::printf("[graphcut] 充填の目標 %.2f: クラスタ %zu 共有する辺 %" PRIu64 "\n", fill, sweep.clusters.size(), sweep.cutEdges);
	}
	const GraphCutClusters clusters{ BuildGraphCutClusters(mesh.indices, mesh.vertices[0].position, sizeof(StaticMeshVertex), mesh.vertices.size(),
		GraphCutClusterSettings{}) };
	ASSERT_FALSE(clusters.clusters.empty());
	const auto canonical = [](std::array<uint32_t, 3> t)
	{
		while (t[0] > t[1] || t[0] > t[2])
		{
			t = { t[1], t[2], t[0] };
		}
		return t;
	};
	std::vector<std::array<uint32_t, 3>> expected{};
	for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
	{
		expected.push_back(canonical({ mesh.indices[i], mesh.indices[i + 1], mesh.indices[i + 2] }));
	}
	std::vector<std::array<uint32_t, 3>> actual{};
	std::vector<uint32_t> actualCluster{};
	for (uint32_t c = 0; c < clusters.clusters.size(); ++c)
	{
		const GraphCutCluster& cluster{ clusters.clusters[c] };
		EXPECT_LE(cluster.triangleCount, kMeshletMaxTriangles);
		EXPECT_LE(cluster.vertexCount, kMeshletMaxVertices);
		for (uint32_t t = 0; t < cluster.triangleCount; ++t)
		{
			std::array<uint32_t, 3> triangle{};
			for (uint32_t k = 0; k < 3; ++k)
			{
				const uint8_t local{ clusters.triangles[cluster.triangleOffset + t * 3 + k] };
				ASSERT_LT(local, cluster.vertexCount);
				triangle[k] = clusters.vertices[cluster.vertexOffset + local];
			}
			actual.push_back(triangle);
			actualCluster.push_back(c);
		}
	}
	const uint64_t graphCutShared{ CountSharedClusterEdges(actual, actualCluster) };
	std::vector<std::array<uint32_t, 3>> actualCanonical{};
	for (const std::array<uint32_t, 3>& t : actual)
	{
		actualCanonical.push_back(canonical(t));
	}
	std::sort(expected.begin(), expected.end());
	std::sort(actualCanonical.begin(), actualCanonical.end());
	EXPECT_EQ(actualCanonical, expected) << "三角形の過不足・巡回順の崩れ";

	// 基準: 貪欲な meshopt_buildMeshlets(今の既定)。
	const size_t maxMeshlets{ meshopt_buildMeshletsBound(mesh.indices.size(), kMeshletMaxVertices, kMeshletMaxTriangles) };
	std::vector<meshopt_Meshlet> meshlets(maxMeshlets);
	std::vector<uint32_t> meshletVertices(maxMeshlets * kMeshletMaxVertices);
	std::vector<unsigned char> meshletTriangles(maxMeshlets * kMeshletMaxTriangles * 3);
	meshlets.resize(meshopt_buildMeshlets(meshlets.data(), meshletVertices.data(), meshletTriangles.data(), mesh.indices.data(), mesh.indices.size(),
		mesh.vertices[0].position, mesh.vertices.size(), sizeof(StaticMeshVertex), kMeshletMaxVertices, kMeshletMaxTriangles, 0.25f));
	std::vector<std::array<uint32_t, 3>> greedy{};
	std::vector<uint32_t> greedyCluster{};
	for (uint32_t m = 0; m < meshlets.size(); ++m)
	{
		for (uint32_t t = 0; t < meshlets[m].triangle_count; ++t)
		{
			std::array<uint32_t, 3> triangle{};
			for (uint32_t k = 0; k < 3; ++k)
			{
				triangle[k] = meshletVertices[meshlets[m].vertex_offset + meshletTriangles[meshlets[m].triangle_offset + t * 3 + k]];
			}
			greedy.push_back(triangle);
			greedyCluster.push_back(m);
		}
	}
	const uint64_t greedyShared{ CountSharedClusterEdges(greedy, greedyCluster) };
	std::printf("[graphcut] 格子 64x64: クラスタ グラフ %zu / 貪欲 %zu、共有する辺 グラフ %" PRIu64 "(診断 %" PRIu64 ")/ 貪欲 %" PRIu64 "\n",
		clusters.clusters.size(), meshlets.size(), graphCutShared, clusters.cutEdges, greedyShared);
	EXPECT_LT(graphCutShared, greedyShared) << "境界の辺が貪欲より減っていない";
	EXPECT_LE(clusters.clusters.size(), meshlets.size()) << "既定(充填 1.0)でクラスタが貪欲より増えた";
	EXPECT_EQ(clusters.cutEdges, graphCutShared) << "診断の数が実際と違う";
}

// §53 グループ化: 全クラスタがどれかのグループに入り、グループは 10 クラスタ以内。グループをまたいで共有される頂点は貪欲な併合より少ない。
// BuildMeshlets 経由(初期クラスタ化とグループ化の両方をグラフ分割)でも DAG は水密で根まで縮む。
TEST(MeshletCookTest, GraphCutGroupingKeepsLimitsAndDagWatertight)
{
	RenderMeshData mesh{ MakeGridMesh(64, 64, 1.5f) };
	BuildMeshlets(mesh);
	const StaticMeshMeshletLod& lod0{ mesh.meshletLods[0] };
	std::vector<uint32_t> clusterIndices{};
	std::vector<uint32_t> clusterIndexCounts{};
	for (uint32_t m = lod0.meshletOffset; m < lod0.meshletOffset + lod0.meshletCount; ++m)
	{
		const std::vector<std::array<uint32_t, 3>> triangles{ ExpandTriangles(mesh, mesh.meshlets[m]) };
		for (const std::array<uint32_t, 3>& t : triangles)
		{
			clusterIndices.insert(clusterIndices.end(), t.begin(), t.end());
		}
		clusterIndexCounts.push_back(static_cast<uint32_t>(triangles.size() * 3));
	}
	const ClusterPartitionInput input{
		.clusterIndices = clusterIndices.data(),
		.totalIndexCount = clusterIndices.size(),
		.clusterIndexCounts = clusterIndexCounts.data(),
		.clusterCount = lod0.meshletCount,
		.vertexPositions = mesh.vertices[0].position,
		.vertexCount = mesh.vertices.size(),
		.vertexPositionsStride = sizeof(StaticMeshVertex),
		.vertexWeights = nullptr,
		.minSharedVertices = 0,
		.targetPartitionSize = 8 };
	// グループをまたいで共有される頂点の数。
	const auto borderVertices = [&](const std::vector<uint32_t>& group)
	{
		std::map<uint32_t, std::set<uint32_t>> groupsOf{};
		size_t offset{ 0 };
		for (size_t c = 0; c < clusterIndexCounts.size(); ++c)
		{
			for (uint32_t i = 0; i < clusterIndexCounts[c]; ++i)
			{
				groupsOf[clusterIndices[offset + i]].insert(group[c]);
			}
			offset += clusterIndexCounts[c];
		}
		uint64_t count{ 0 };
		for (const auto& [vertex, groups] : groupsOf)
		{
			count += groups.size() > 1 ? 1u : 0u;
		}
		return count;
	};
	std::vector<uint32_t> greedy(lod0.meshletCount);
	const size_t greedyCount{ PartitionClustersWeighted(greedy.data(), input) };
	// 同じグループ数で比べる(グループが大きいほど境界は減るので、数が違うと比べられない)。
	std::vector<uint32_t> graphCut(lod0.meshletCount);
	const size_t graphCutCount{ PartitionClustersGraphCut(graphCut.data(), input, greedyCount) };
	EXPECT_EQ(graphCutCount, greedyCount) << "指定したグループ数にならない";
	std::vector<uint32_t> defaultGroups(lod0.meshletCount);
	EXPECT_EQ(PartitionClustersGraphCut(defaultGroups.data(), input), (lod0.meshletCount + 7) / 8) << "既定のグループ数 = ⌈クラスタ数 / 8⌉";
	std::vector<uint32_t> sizes(graphCutCount, 0);
	for (const uint32_t g : graphCut)
	{
		ASSERT_LT(g, graphCutCount);
		++sizes[g];
	}
	for (const uint32_t size : sizes)
	{
		EXPECT_GE(size, 1u);
		EXPECT_LE(size, 10u);
	}
	const uint64_t graphCutBorder{ borderVertices(graphCut) };
	const uint64_t greedyBorder{ borderVertices(greedy) };
	std::printf("[graphcut] グループ: グラフ %zu 個・境界の頂点 %" PRIu64 " / 貪欲 %zu 個・%" PRIu64 "\n", graphCutCount, graphCutBorder, greedyCount, greedyBorder);
	EXPECT_LT(graphCutBorder, greedyBorder) << "グループ境界の頂点が貪欲より減っていない";

	RenderMeshData dag{ MakeGridMesh(64, 64, 1.5f) };
	MeshletBuildOptions options{};
	options.clusterPartitioning = MeshletClusterPartitioning::GraphCut;
	options.graphCutGrouping = true;
	BuildMeshlets(dag, options);
	ASSERT_FALSE(dag.meshlets.empty());
	EXPECT_EQ(CountDagGroupsWithBoundaryMismatch(dag), 0u) << "グラフ分割の DAG のグループの外周が簡約の前後で一致しない";
	EXPECT_LE(ComputeMeshletDagMetrics(dag).rootClusterCount, 8u) << "根まで縮まない";
	std::string tableError{};
	EXPECT_TRUE(ValidateMeshletMaterialTables(Span<const StaticMeshMeshlet>{ dag.meshlets.data(), dag.meshlets.size() },
		Span<const uint32_t>{ dag.meshletTriangles.data(), dag.meshletTriangles.size() }, 0, 3, &tableError)) << tableError;
}

// 重み付きグループ化: 真ん中のクラスタ B の両隣 A と C が同じ数の頂点を共有するとき、B と C の境界の頂点に重みを付けると B は C と
// 組む(重み無しなら先に見つかる A と組む)。共有の切り捨て(minSharedVertices > 共有数)は隣接を全部切る(位置なしなら全部が単独)。
TEST(MeshletCookTest, WeightedPartitionPrefersLockedBorder)
{
	// x 方向に A(6 セル)・B(4 セル)・C(6 セル)を並べた 4 行の格子。隣同士は 5 頂点の列を共有する。
	constexpr uint32_t kRows{ 4 };
	constexpr uint32_t kColumns{ 16 };
	std::vector<float> positions{};
	for (uint32_t z = 0; z <= kRows; ++z)
	{
		for (uint32_t x = 0; x <= kColumns; ++x)
		{
			positions.insert(positions.end(), { static_cast<float>(x), 0.0f, static_cast<float>(z) });
		}
	}
	const auto vertexAt{ [&](const uint32_t x, const uint32_t z) { return z * (kColumns + 1) + x; } };
	std::vector<uint32_t> clusterIndices{};
	std::vector<uint32_t> clusterIndexCounts{};
	const uint32_t columnSplits[4]{ 0, 6, 10, 16 };
	for (uint32_t c = 0; c < 3; ++c)
	{
		const size_t before{ clusterIndices.size() };
		for (uint32_t z = 0; z < kRows; ++z)
		{
			for (uint32_t x = columnSplits[c]; x < columnSplits[c + 1]; ++x)
			{
				clusterIndices.insert(clusterIndices.end(), { vertexAt(x, z), vertexAt(x, z + 1), vertexAt(x + 1, z),
					vertexAt(x + 1, z), vertexAt(x, z + 1), vertexAt(x + 1, z + 1) });
			}
		}
		clusterIndexCounts.push_back(static_cast<uint32_t>(clusterIndices.size() - before));
	}
	const size_t vertexCount{ positions.size() / 3 };
	std::vector<uint32_t> weights(vertexCount, 1u);
	for (uint32_t z = 0; z <= kRows; ++z)
	{
		weights[vertexAt(10, z)] = 11u; // B と C の境界 = 前の段で固定した頂点
	}
	const auto partition{ [&](const uint32_t* vertexWeights, const uint32_t minShared, const bool withPositions)
	{
		std::vector<uint32_t> result(3);
		const size_t count{ PartitionClustersWeighted(result.data(), ClusterPartitionInput{
			.clusterIndices = clusterIndices.data(),
			.totalIndexCount = clusterIndices.size(),
			.clusterIndexCounts = clusterIndexCounts.data(),
			.clusterCount = 3,
			.vertexPositions = withPositions ? positions.data() : nullptr,
			.vertexCount = vertexCount,
			.vertexPositionsStride = 3 * sizeof(float),
			.vertexWeights = vertexWeights,
			.minSharedVertices = minShared,
			.targetPartitionSize = 2 }) };
		return std::make_pair(count, result);
	} };
	const auto [plainCount, plain]{ partition(nullptr, 0, true) };
	EXPECT_EQ(plainCount, 2u);
	EXPECT_EQ(plain[0], plain[1]) << "重み無しでは B は先に見つかる A と組む(前提)";
	EXPECT_NE(plain[1], plain[2]);
	const auto [weightedCount, weighted]{ partition(weights.data(), 0, true) };
	EXPECT_EQ(weightedCount, 2u);
	EXPECT_EQ(weighted[1], weighted[2]) << "境界に重みを付けると B は C と組む";
	EXPECT_NE(weighted[0], weighted[1]);
	const auto [cutCount, cut]{ partition(nullptr, 6, false) };
	EXPECT_EQ(cutCount, 3u) << "共有 5 < 6 で隣接が全部切れ、位置なしなら全部が単独";
	(void)cut;
	const auto [keptCount, kept]{ partition(nullptr, 5, false) };
	EXPECT_EQ(keptCount, 2u) << "共有 5 ≥ 5 は切らない";
	(void)kept;
}

// 重み付きグループ化を BuildMeshlets 経由で(MeshletCookQuality.md §11): 重み 10 の cook は、前の段の境界のうちこの段でグループの内側に入った
// 頂点の割合が重み 0 より下がらず、DAG は水密で根まで縮む。重みの受け渡し(BuildDagLevel → PartitionClustersWeighted)を切ると割合が
// 重み 0 と同じになって落ちる。診断の数も確かめる(数えていなければ 0 で落ちる)。
TEST(MeshletCookTest, WeightedGroupingReleasesMoreBorderVerticesThroughBuildMeshlets)
{
	struct Result final
	{
		MeshletBuildDiagnostics diagnostics{};
		double released{ 0.0 };
		uint32_t roots{ 0 };
		uint32_t mismatches{ 0 };
	};
	const auto cook{ [](const uint32_t weight)
	{
		RenderMeshData mesh{ MakeGridMesh(64, 64, 1.5f) };
		Result r{};
		MeshletBuildOptions options{};
		options.groupLockedBorderWeight = weight;
		options.groupMinSharedVertices = 0;
		// 格子は 2 材質。比べる割合はグループ化の重み以外(材質の罰金)でも DAG が変わって揺れる(重み 0 では 82.5% 対 82.8% で逆転。
		// MeshletMultiMaterialClusters.md §9.1)ので、この入力で確かめた材質の重み 0.5 に固定してグループ化の重みだけを変える。
		options.materialAttributeWeight = 0.5f;
		options.diagnostics = &r.diagnostics;
		BuildMeshlets(mesh, options);
		r.released = r.diagnostics.previousBorderVertices != 0
			? static_cast<double>(r.diagnostics.releasedBorderVertices) / static_cast<double>(r.diagnostics.previousBorderVertices) : 0.0;
		r.roots = ComputeMeshletDagMetrics(mesh).rootClusterCount;
		r.mismatches = CountDagGroupsWithBoundaryMismatch(mesh);
		return r;
	} };
	const Result plain{ cook(0) };
	const Result weighted{ cook(10) };
	std::printf("[wgroup] grid: weight 0 released %.1f%% (%llu / %llu) roots %u | weight 10 released %.1f%% (%llu / %llu) roots %u levels %u\n",
		plain.released * 100.0, static_cast<uint64_t>(plain.diagnostics.releasedBorderVertices),
		static_cast<uint64_t>(plain.diagnostics.previousBorderVertices), plain.roots,
		weighted.released * 100.0, static_cast<uint64_t>(weighted.diagnostics.releasedBorderVertices),
		static_cast<uint64_t>(weighted.diagnostics.previousBorderVertices), weighted.roots, weighted.diagnostics.dagLevels);
	ASSERT_GT(plain.diagnostics.previousBorderVertices, 0u) << "診断が前の段の境界を数えていない";
	ASSERT_GT(weighted.diagnostics.previousBorderVertices, 0u);
	EXPECT_GE(weighted.diagnostics.dagLevels, 2u) << "前提: 段が 2 つ以上ある(境界の受け渡しが起きる)";
	EXPECT_GT(weighted.released, plain.released) << "重みを付けても前の段の境界がグループの内側に入らない(重みが分割器へ届いていない)";
	EXPECT_LE(weighted.roots, 8u) << "重み付きで根まで縮まない";
	EXPECT_EQ(weighted.mismatches, 0u) << "重み付きのグループの外周が簡約の前後で一致しない";
}

TEST(MeshletCookTest, DagMetricsShowHealthyConvergenceOnDenseGrid)
{
	RenderMeshData mesh{ MakeGridMesh(64, 64, 1.5f) };
	BuildMeshlets(mesh);
	ASSERT_FALSE(mesh.meshlets.empty());
	ASSERT_FALSE(mesh.meshletCullInfo.empty()) << "DAG(cullInfo)が構築されていない";

	const MeshletDagMetrics metrics{ ComputeMeshletDagMetrics(mesh) };
	std::printf("[dagmetrics] lod0=%u dag=%u (ratio=%.2f) roots=%u tiny=%u lod0Fill=%.2f coarseFill=%.2f\n",
		metrics.lod0MeshletCount, metrics.dagMeshletCount, metrics.dagRatio,
		metrics.rootClusterCount, metrics.tinyMeshletCount,
		metrics.lod0FillRate, metrics.coarseFillRate);

	// 粗クラスタの量: 半減を繰り返す理想 DAG は lod0 と同数程度(幾何級数和 ≈1.0)。半分以上を要求。
	EXPECT_GT(metrics.dagRatio, 0.5f) << "DAG の粗クラスタが少なすぎる(簡約が早期停滞)";
	// 収束: 完全収束 = 1 本の root(全体 DAG。MeshletMultiMaterialClusters.md K1)。細切れ許容でも 8 まで。
	EXPECT_LE(metrics.rootClusterCount, 8u) << "root クラスタが多い = 簡約の鎖が細切れ(METIS 検討の兆候)";
	// 微小クラスタ(<16 三角形)は全体の 10% 未満。
	EXPECT_LT(metrics.tinyMeshletCount, static_cast<uint32_t>(mesh.meshlets.size() / 10 + 1))
		<< "微小クラスタが多い(グルーピング/簡約の品質問題)";
	// LOD0 は敷き詰め(グリッドなので ~100%)、粗クラスタも 50% 以上の充填。
	EXPECT_GT(metrics.lod0FillRate, 0.8f);
	EXPECT_GT(metrics.coarseFillRate, 0.5f) << "粗クラスタの fill rate が低い(細切れ)";
}

// マテリアル境界の頂点が属性(UV)の違いで分かれている(index を共有しない)メッシュでも、DAG の各グループの外周が
// 簡約の前後で一致する = 隣のサブメッシュとの境界にひび割れが出ない。実アセットの境界はたいていこの形
// (取り込みの溶接は全属性一致のときだけ)。サブメッシュ境界は位置で固定する(段階 1。MeshletBoundaryPricing.md §1.2)ので、index の
// 共有だけで境界を判定すると、境界が固定されず両側で別々に動く。継ぎ目(UV の違い)そのものは固定せず値段づけ(D1)= 境界は動きうるが、
// 位置の外周(グループの members と generated)は水密のまま。注: 段階 1 ではサブメッシュ境界が permanentLock で全段固定されるので、
// 「持ち越しを外す」「LockGroupBorders の複製ロックを外す」のどちらでもこのテストは落ちない(実測。MeshletBoundaryPricing.md §5.3 の 13)。
// 持ち越しの検出は DagKeepsBorderWithStalledRootsWatertight が持つ。
TEST(MeshletCookTest, DagKeepsSplitMaterialBorderWatertight)
{
	// 分かれ方 2 通り: UV が違う(テクスチャの継ぎ目でもある)/ 法線だけが違う(硬いエッジ)。どちらも継ぎ目としては固定しない。
	for (const bool splitByNormal : { false, true })
	{
		SCOPED_TRACE(splitByNormal ? "split by normal" : "split by uv");
		RenderMeshData mesh{ MakeGridMesh(64, 64, 1.5f) };
		// 後半サブメッシュが使う境界(z = 64/2)の頂点を、属性だけ変えた複製へ付け替える。
		const uint32_t borderZ{ 32 };
		std::map<uint32_t, uint32_t> duplicateOf{};
		const StaticMeshSubMesh& back{ mesh.subMeshes[1] };
		for (uint32_t i = back.firstIndex; i < back.firstIndex + back.indexCount; ++i)
		{
			const uint32_t vertex{ mesh.indices[i] };
			if (mesh.vertices[vertex].position[2] != static_cast<float>(borderZ))
			{
				continue;
			}
			auto [it, inserted] = duplicateOf.emplace(vertex, static_cast<uint32_t>(mesh.vertices.size()));
			if (inserted)
			{
				StaticMeshVertex copy{ mesh.vertices[vertex] };
				if (splitByNormal)
				{
					copy.normal[0] = 0.6f;
					copy.normal[1] = 0.8f;
				}
				else
				{
					copy.uv[0] += 0.5f;
				}
				mesh.vertices.push_back(copy);
			}
			mesh.indices[i] = it->second;
		}
		ASSERT_EQ(duplicateOf.size(), 65u);
		BuildMeshlets(mesh);
		ASSERT_FALSE(mesh.dagGroups.empty());
		EXPECT_EQ(CountDagGroupsWithBoundaryMismatch(mesh), 0u)
			<< "簡約の前後で DAG グループの外周が変わった(分かれたマテリアル境界が固定されていない = ひび割れ)";
	}
}

namespace
{
	// 起伏グリッドの x < facetBelowX のセルを、三角形ごとに頂点を複製した「面ごとに頂点が分かれた」領域にする(面法線を持つ)。
	// uniqueUvPerFace = 三角形ごとに UV もずらす(テクスチャの継ぎ目だらけ = 継ぎ目を守る簡約では潰せない)。
	RenderMeshData MakeFacetedGrid(const uint32_t cells, const float facetBelowX, const bool uniqueUvPerFace)
	{
		const RenderMeshData smooth{ MakeGridMesh(cells, cells, 1.5f) };
		RenderMeshData mesh{};
		mesh.vertices = smooth.vertices;
		for (size_t i = 0; i + 2 < smooth.indices.size(); i += 3)
		{
			const uint32_t tri[3]{ smooth.indices[i], smooth.indices[i + 1], smooth.indices[i + 2] };
			const bool faceted{ smooth.vertices[tri[0]].position[0] < facetBelowX && smooth.vertices[tri[1]].position[0] < facetBelowX
				&& smooth.vertices[tri[2]].position[0] < facetBelowX };
			if (!faceted)
			{
				mesh.indices.insert(mesh.indices.end(), { tri[0], tri[1], tri[2] });
				continue;
			}
			const Vector3f p0{ smooth.vertices[tri[0]].position[0], smooth.vertices[tri[0]].position[1], smooth.vertices[tri[0]].position[2] };
			const Vector3f p1{ smooth.vertices[tri[1]].position[0], smooth.vertices[tri[1]].position[1], smooth.vertices[tri[1]].position[2] };
			const Vector3f p2{ smooth.vertices[tri[2]].position[0], smooth.vertices[tri[2]].position[1], smooth.vertices[tri[2]].position[2] };
			const Vector3f faceNormal{ Vector3f::Cross(p1 - p0, p2 - p0).NormalizedOr(Vector3f{ 0.0f, 1.0f, 0.0f }) };
			const float uvOffset{ uniqueUvPerFace ? 0.01f * static_cast<float>((i / 3) % 97) : 0.0f };
			for (const uint32_t corner : tri)
			{
				StaticMeshVertex copy{ smooth.vertices[corner] };
				copy.normal[0] = faceNormal.GetX();
				copy.normal[1] = faceNormal.GetY();
				copy.normal[2] = faceNormal.GetZ();
				copy.uv[0] += uvOffset;
				mesh.indices.push_back(static_cast<uint32_t>(mesh.vertices.size()));
				mesh.vertices.push_back(copy);
			}
		}
		mesh.subMeshes.push_back(StaticMeshSubMesh{ .firstIndex = 0, .indexCount = static_cast<uint32_t>(mesh.indices.size()), .materialSlot = 0 });
		mesh.boundsMin = smooth.boundsMin;
		mesh.boundsMax = smooth.boundsMax;
		return mesh;
	}
}

// 簡約が進まないクラスタと隣り合う領域でも、DAG の各グループの外周が簡約の前後で一致する。進まなかったクラスタをその段で根に
// 確定させて以後の段から外すと、隣のグループが後の段で簡約されるときに共有する縁が固定されず動く(ひび割れ)。Prune(非連結成分を
// 消す)も、誤差上限が無いと同じグループに入った離れた島を固定した縁ごと消して穴を開ける。
// 止まる領域は MeshletBuildOptions::pinnedVertexLock(テスト専用の固定。MeshletBoundaryPricing.md §4.1 の 5)で作る: 継ぎ目は固定しない(D1)
// ので「三角形ごとに UV まで分かれた領域」ではもう止まらない。固定するのは領域の**内側**(x < 23)だけで、止まる領域と隣の領域が共有する
// 境界線(x == 23。MakeFacetedGrid(…, 24, …) は 3 頂点とも x < 24 の三角形 = セル x ≤ 22 を面ごとに分けるので、分かれた領域と滑らかな領域が
// 共有する位置は x == 23)は含めない: 境界線まで固定すると、持ち越しが壊れても注入の Lock が縁を守ってしまい検出できない。
// sloppy への退避(MeshletCookQuality.md §3)は固定した頂点を動かさないので止まる前提は壊れないが、従来どおり切って通常経路だけを見る。
TEST(MeshletCookTest, DagKeepsBorderWithStalledRootsWatertight)
{
	RenderMeshData mesh{ MakeFacetedGrid(64, 24.0f, /*uniqueUvPerFace*/ true) };
	constexpr float kPinnedBelowX{ 23.0f };
	std::vector<unsigned char> pinned(mesh.vertices.size(), 0);
	size_t pinnedCount{ 0 };
	for (size_t v = 0; v < mesh.vertices.size(); ++v)
	{
		if (mesh.vertices[v].position[0] < kPinnedBelowX)
		{
			pinned[v] = meshopt_SimplifyVertex_Lock;
			++pinnedCount;
		}
	}
	ASSERT_GT(pinnedCount, 0u);
	BuildMeshlets(mesh, MeshletBuildOptions{ .sloppyFallback = false, .pinnedVertexLock = pinned });
	ASSERT_FALSE(mesh.dagGroups.empty());
	// 前提: 簡約が止まって根が残るクラスタがある(固定した領域の内側のクラスタは縮まない)。
	const MeshletDagMetrics metrics{ ComputeMeshletDagMetrics(mesh) };
	ASSERT_GT(metrics.rootClusterCount, 4u) << "前提が壊れた: 簡約が止まって根に残るクラスタが無い";
	EXPECT_EQ(CountDagGroupsWithBoundaryMismatch(mesh), 0u)
		<< "簡約の前後で DAG グループの外周が変わった(簡約が止まったクラスタとの境界が固定されていない・穴 = ひび割れ)";
}

// 小さい部品が多いメッシュ(柵・装飾の小物)も根まで縮む: 隣と縁を共有しない部品は、目標の三角形数に届かないとき小さい順に
// 消す(遠くで小さい部品が消える = 正しい LOD。消した部品の半径を誤差に入れる)。消しても外周は変わらない(穴を開けない)。
// 面ごとに UV を変えた箱は継ぎ目を固定しない(MeshletBoundaryPricing.md D1)ので Permissive の縮約でも縮む(潰れて消えることもある)。
// 縮約で目標に届かないグループでは部品の削除が残りを消す。検査(根の三角形 < 5%・外周一致)は固定の有無に依らない。
TEST(MeshletCookTest, DagPrunesSmallDetachedPartsWithoutHoles)
{
	RenderMeshData mesh{ MakeGridMesh(32, 32, 1.5f) };
	mesh.subMeshes.assign(1, StaticMeshSubMesh{ .firstIndex = 0, .indexCount = static_cast<uint32_t>(mesh.indices.size()), .materialSlot = 0 });
	// グリッドの上 3m に、0.2m 角の閉じた箱(12 三角形)を 8×8 個、離して浮かべる。面ごとに UV を変える(継ぎ目だらけの小物)。
	constexpr uint32_t kBoxFaces[6][4]{ { 0, 2, 1, 3 }, { 4, 5, 6, 7 }, { 0, 1, 4, 5 }, { 2, 6, 3, 7 }, { 0, 4, 2, 6 }, { 1, 3, 5, 7 } };
	for (uint32_t z = 0; z < 8; ++z)
	{
		for (uint32_t x = 0; x < 8; ++x)
		{
			const float ox{ 2.0f + 4.0f * static_cast<float>(x) };
			const float oz{ 2.0f + 4.0f * static_cast<float>(z) };
			for (uint32_t face = 0; face < 6; ++face)
			{
				const uint32_t base{ static_cast<uint32_t>(mesh.vertices.size()) };
				for (uint32_t k = 0; k < 4; ++k)
				{
					const uint32_t corner{ kBoxFaces[face][k] };
					StaticMeshVertex v{};
					v.position[0] = ox + ((corner & 1u) != 0 ? 0.2f : 0.0f);
					v.position[1] = 3.0f + ((corner & 2u) != 0 ? 0.2f : 0.0f);
					v.position[2] = oz + ((corner & 4u) != 0 ? 0.2f : 0.0f);
					v.normal[1] = 1.0f;
					v.uv[0] = static_cast<float>(face) + static_cast<float>(k & 1u);
					v.uv[1] = static_cast<float>(k >> 1);
					mesh.vertices.push_back(v);
				}
				// 面の 2 三角形(巻き順はどちらでもよい: 部品として残るか消えるかだけを見る)。
				mesh.indices.insert(mesh.indices.end(), { base, base + 1, base + 2, base + 2, base + 1, base + 3 });
			}
		}
	}
	mesh.subMeshes[0].indexCount = static_cast<uint32_t>(mesh.indices.size());
	mesh.boundsMax = Vector3f{ 32.0f, 3.0f, 32.0f };
	const size_t lod0Triangles{ mesh.indices.size() / 3 };
	BuildMeshlets(mesh);
	ASSERT_FALSE(mesh.dagGroups.empty());
	uint64_t rootTriangles{ 0 };
	for (size_t m = 0; m < mesh.meshletCullInfo.size(); ++m)
	{
		if (mesh.meshletCullInfo[m].parentError > 1.0e30f)
		{
			rootTriangles += TriCountOf(mesh.meshlets[m]);
		}
	}
	EXPECT_LT(rootTriangles * 20, lod0Triangles) << "小さい部品が消えず根に残る(根に LOD0 の 5% 以上)";
	EXPECT_EQ(CountDagGroupsWithBoundaryMismatch(mesh), 0u) << "部品を消して隣と共有する縁が変わった(穴)";
}

namespace
{
	[[nodiscard]] std::vector<std::array<PositionKey, 3>> PositionTrianglesOfIndices(const RenderMeshData& mesh, const std::vector<uint32_t>& indices)
	{
		std::vector<std::array<PositionKey, 3>> triangles{};
		for (size_t i = 0; i + 2 < indices.size(); i += 3)
		{
			triangles.push_back({ PositionOf(mesh, indices[i]), PositionOf(mesh, indices[i + 1]), PositionOf(mesh, indices[i + 2]) });
		}
		return triangles;
	}
}

// sloppy への退避(MeshletCookQuality.md §3)の本体を公開関数 SimplifySloppyIndices で直接見る(MeshletBoundaryPricing.md §5.1 の (b))。
// 継ぎ目は固定しない(D1)ので「継ぎ目だらけで通常の簡約が止まる領域」は作れず、裏返りで止まる幾何(市松の起伏・固定した平面の上の尖塔)
// でも退避の結果は辺多様体でなくなって採用されない(実機で確認)= DAG の止まりに依存せず、起伏の格子 1 枚を 1 グループとして渡す。
// (1) 開いた縁(格子の外周)を渡す: 結果は入力より短く(目標 = 半分)、外周(位置の辺)が入力と一致し、誤差 > 0。退避そのものを外す
// (空を返す)と落ちる。(2) 開いた縁を渡さない: 縁の頂点が併合されて外周が変わる結果になるので採用しない(空)。採用判定を外すと落ちる。
// 注: sloppy は位相を保たないので、DAG の中で採用される結果は一部にとどまり、根まで縮む保証はない。
TEST(MeshletCookTest, SloppyFallbackShortensGroupAndRejectsChangedBoundary)
{
	const RenderMeshData mesh{ MakeGridMesh(32, 32, 1.5f) };
	std::vector<uint32_t> remap(mesh.vertices.size());
	for (uint32_t v = 0; v < static_cast<uint32_t>(mesh.vertices.size()); ++v)
	{
		remap[v] = v; // 位置は一意
	}
	std::map<PositionKey, uint32_t> vertexOfPosition{};
	for (uint32_t v = 0; v < static_cast<uint32_t>(mesh.vertices.size()); ++v)
	{
		vertexOfPosition[PositionOf(mesh, v)] = v;
	}
	const std::set<PositionEdge> inputBoundary{ BoundaryEdgesOf(PositionTrianglesOfIndices(mesh, mesh.indices)) };
	std::vector<unsigned char> openBorder(mesh.vertices.size(), 0);
	for (const PositionEdge& edge : inputBoundary)
	{
		openBorder[vertexOfPosition.at(edge.first)] = 1;
		openBorder[vertexOfPosition.at(edge.second)] = 1;
	}
	const std::vector<unsigned char> noLock{};
	const size_t target{ mesh.indices.size() / 2 };
	float error{ 0.0f };
	const std::vector<uint32_t> adopted{ SimplifySloppyIndices(mesh, mesh.indices, noLock, remap, openBorder, target, &error) };
	ASSERT_FALSE(adopted.empty()) << "退避の結果が採用されない(外周が変わったか辺多様体でない)";
	EXPECT_LT(adopted.size(), mesh.indices.size()) << "退避で三角形が減らない";
	EXPECT_LE(adopted.size(), target + target / 4) << "退避が目標(半分)に大きく届かない";
	EXPECT_GT(error, 0.0f) << "起伏の格子なのに退避の誤差が 0";
	EXPECT_EQ(BoundaryEdgesOf(PositionTrianglesOfIndices(mesh, adopted)), inputBoundary) << "採用した結果の外周が入力と違う";
	std::printf("[sloppy] 直接: %zu → %zu index(目標 %zu)誤差 %.4g\n", mesh.indices.size(), adopted.size(), target, static_cast<double>(error));
	// (2) 開いた縁を渡さない = 縁の頂点が併合される → 外周が変わる → 採用しない。
	float rejectedError{ -1.0f };
	const std::vector<uint32_t> rejected{ SimplifySloppyIndices(mesh, mesh.indices, noLock, remap, std::vector<unsigned char>{}, target, &rejectedError) };
	EXPECT_TRUE(rejected.empty()) << "外周が変わる結果(縁の頂点を併合)を採用した";
	EXPECT_EQ(rejectedError, 0.0f);
}

// 表裏を重ねた面(同じ位置に逆向きの三角形。カード状の葉・布)は辺の使用回数が 4 で、外周の比較では中の穴を見分けられない。
// 退避はそういう入力(辺多様体でない)には掛からず、DAG は退避なしと同一になる。入力の辺多様体の検査を外すと退避が掛かって根の数が
// 変わる(= 検出できない穴が入り得る)。
TEST(MeshletCookTest, SloppyFallbackSkipsDoubleSidedMesh)
{
	const auto makeDoubleSided{ []()
	{
		RenderMeshData mesh{ MakeFacetedGrid(64, 24.0f, /*uniqueUvPerFace*/ true) };
		const size_t singleSided{ mesh.indices.size() };
		for (size_t i = 0; i + 2 < singleSided; i += 3)
		{
			mesh.indices.insert(mesh.indices.end(), { mesh.indices[i], mesh.indices[i + 2], mesh.indices[i + 1] });
		}
		mesh.subMeshes[0].indexCount = static_cast<uint32_t>(mesh.indices.size());
		return mesh;
	} };
	RenderMeshData withoutFallback{ makeDoubleSided() };
	BuildMeshlets(withoutFallback, MeshletBuildOptions{ .sloppyFallback = false });
	RenderMeshData mesh{ makeDoubleSided() };
	BuildMeshlets(mesh);
	ASSERT_FALSE(mesh.dagGroups.empty());
	EXPECT_EQ(ComputeMeshletDagMetrics(mesh).rootClusterCount, ComputeMeshletDagMetrics(withoutFallback).rootClusterCount)
		<< "表裏を重ねた面に sloppy への退避が掛かった(穴を見分けられない入力)";
	EXPECT_EQ(mesh.meshlets.size(), withoutFallback.meshlets.size());
	EXPECT_EQ(mesh.meshletVertices, withoutFallback.meshletVertices) << "退避あり / なしで DAG が違う";
	EXPECT_EQ(mesh.meshletTriangles, withoutFallback.meshletTriangles);
	ASSERT_EQ(mesh.dagGroups.size(), withoutFallback.dagGroups.size());
	for (size_t g = 0; g < mesh.dagGroups.size(); ++g)
	{
		EXPECT_EQ(mesh.dagGroups[g].members, withoutFallback.dagGroups[g].members) << "グループ " << g;
		EXPECT_EQ(mesh.dagGroups[g].generated, withoutFallback.dagGroups[g].generated) << "グループ " << g;
		EXPECT_FLOAT_EQ(mesh.dagGroups[g].error, withoutFallback.dagGroups[g].error) << "グループ " << g;
	}
	// 外周の食い違いの数も同じ(表裏の面では通常簡約でも 1 グループ食い違う = 退避とは別の既存の挙動。ここでは差が無いことだけを見る)。
	EXPECT_EQ(CountDagGroupsWithBoundaryMismatch(mesh), CountDagGroupsWithBoundaryMismatch(withoutFallback));
}

// sloppy の採用判定そのもの(SloppyCandidateKeepsBoundary。MeshletCookQuality.md §3)に負例を直接当てる。テストの
// CountDagGroupsWithBoundaryMismatch は開いた縁の頂点どうしの辺を比べない(通常簡約が縁をなぞって縮むのを許す)ので、
// 「縁の頂点どうしを結ぶ内部の辺が消えた」候補はそちらでは見逃す。判定を頂点の印で除外する実装に戻すと (2) が落ちる。
TEST(MeshletCookTest, SloppyCandidateBoundaryCheckRejectsHolesAndNonManifold)
{
	// 位置の代表 = 自分自身(重複頂点なし)。
	std::vector<uint32_t> remap(16);
	for (uint32_t i = 0; i < 16; ++i)
	{
		remap[i] = i;
	}
	// (1) 四角形 ABC + ACD(全頂点が開いた縁の上)。候補 = 同じ 2 枚 → 採用。
	const std::vector<uint32_t> quad{ 0, 1, 2, 0, 2, 3 };
	EXPECT_TRUE(SloppyCandidateKeepsBoundary(quad, quad, remap));
	// (2) 片側 ACD だけ(対角線 AC = 縁の頂点どうしを結ぶ内部の辺が新しい縁になる = 穴)→ 拒否。
	EXPECT_FALSE(SloppyCandidateKeepsBoundary(quad, std::vector<uint32_t>{ 0, 2, 3 }, remap));
	// (3) 2×2 の格子(中央の頂点 4)を、中央を囲む 4 枚にまとめた候補 = 外周(8 辺)は同じ → 採用。縁 1 枚を落とした候補 → 拒否。
	//     頂点: 0 1 2 / 3 4 5 / 6 7 8
	const std::vector<uint32_t> grid{ 0, 3, 4, 0, 4, 1, 1, 4, 5, 1, 5, 2, 3, 6, 7, 3, 7, 4, 4, 7, 8, 4, 8, 5 };
	const std::vector<uint32_t> fan{ 0, 3, 4, 0, 4, 1, 1, 4, 2, 2, 4, 5, 3, 6, 4, 4, 6, 7, 4, 7, 8, 4, 8, 5 };
	EXPECT_TRUE(SloppyCandidateKeepsBoundary(grid, fan, remap));
	std::vector<uint32_t> fanWithHole{ fan };
	fanWithHole.resize(fan.size() - 3);
	EXPECT_FALSE(SloppyCandidateKeepsBoundary(grid, fanWithHole, remap));
	// (4) 表裏を重ねた 2×2 の格子(辺の使用回数 4 = 辺多様体でない)→ 入力の時点で拒否(候補が同一でも)。
	std::vector<uint32_t> doubleSided{ grid };
	for (size_t i = 0; i + 2 < grid.size(); i += 3)
	{
		doubleSided.insert(doubleSided.end(), { grid[i], grid[i + 2], grid[i + 1] });
	}
	EXPECT_FALSE(SloppyCandidateKeepsBoundary(doubleSided, doubleSided, remap));
	// (5) 候補が辺多様体でなくなった(同じ三角形を 2 回)→ 拒否。
	std::vector<uint32_t> folded{ fan };
	folded.insert(folded.end(), { 0, 3, 4 });
	folded.insert(folded.end(), { 0, 3, 4 });
	EXPECT_FALSE(SloppyCandidateKeepsBoundary(grid, folded, remap));
}

// 削除した部品の誤差(PruneFreeComponents = 消した連結成分の半径)は辺の長さの上限で打ち消されない(MeshletCookQuality.md §1 の式の
// 下限)。部品 = 低い四角い帯(一辺 0.3 m・高さ 0.03 m・側面 4 枚 = 8 三角形・開いた縁が上下。継ぎ目なし)。帯の頂点は全部が開いた縁の
// 上(meshoptimizer の Border)で、縁に沿って隣へ潰すと隣の側面の三角形が約 90° 回る = 裏返り判定(約 75° 超)で拒まれ、縁でない辺
// (縦・対角)は Border どうしでは潰せない = 辺縮約では一切縮まない。継ぎ目を固定しない段階 1(MeshletBoundaryPricing.md D1)では
// 「面ごとの UV で守られた棒」は縮約で短くなる(消えても縮約の誤差で測られる)ので、幾何で止まる部品に変えた。細長い四面体も候補
// だったが、四面体は全部の二面角が 75.5° 以上にはならない(正四面体 70.5°)= どこかの辺縮約が通るので採らなかった。
// 帯を小さなセル(0.05 m)の面の上に浮かべると、辺の上限(帯の最長辺 ≈ 0.30 の半分 = 0.15 m)より部品の半径(約 0.21 m)が大きい。
// 面の頂点は pinnedVertexLock で全部固定する: 固定しないと面が段ごとに縮んで、帯が消える段では面の最後の縮約の誤差(縁の拘束 ≈ 1 m)が
// 部品の半径より大きくなり、部品の誤差が段の誤差を決めない(実機: L5 で面 6 枚 → 0 と同時に帯 8 個が消え stepError 1.056)。固定すると
// 面は縮約できず、段 1 で簡約が 1 つも進まない(誤差 0)まま目標に届かず、帯だけが部品の削除で消える = 部品の誤差が段の誤差を決める。
// 帯ごとに三角形を追跡し、members に有って generated に無い帯(= 縮まらないので部品の削除で消えた)を持つグループの段の誤差は、
// その帯の members 時点の半径 × 0.9 以上。sloppy は切る(格子併合は帯を縮められるので、消す経路を部品の削除だけにする)。
// 式の max(…, 削除した部品の誤差) を外すと段の誤差が 0 になって落ちる(診断 stepErrorFromPrune > 0 の前提も落ちる)。部品の削除そのものを
// 外すと何も進まず DAG が空になって落ちる。消えた部品の半径に辺の上限を掛けると値の検査(0.15 < 0.19)が落ちる。
TEST(MeshletCookTest, PrunedComponentErrorIsNotCappedByEdgeLength)
{
	RenderMeshData mesh{ MakeGridMesh(32, 32, 0.0f) };
	constexpr float kCell{ 0.05f };
	for (StaticMeshVertex& v : mesh.vertices)
	{
		v.position[0] *= kCell;
		v.position[2] *= kCell;
	}
	std::vector<unsigned char> pinned(mesh.vertices.size(), meshopt_SimplifyVertex_Lock); // 面の頂点 = ここまでの全部を固定(帯は後ろに足す = 自由)
	mesh.subMeshes.assign(1, StaticMeshSubMesh{ .firstIndex = 0, .indexCount = static_cast<uint32_t>(mesh.indices.size()), .materialSlot = 0 });
	constexpr float kBandSide{ 0.3f };
	constexpr float kBandHeight{ 0.03f };
	constexpr float kBandY{ 1.0f };
	constexpr uint32_t kBandsPerAxis{ 4 };
	constexpr float kBandPitch{ 0.4f };
	for (uint32_t z = 0; z < kBandsPerAxis; ++z)
	{
		for (uint32_t x = 0; x < kBandsPerAxis; ++x)
		{
			const float ox{ 0.05f + kBandPitch * static_cast<float>(x) };
			const float oz{ 0.05f + kBandPitch * static_cast<float>(z) };
			// 四角い帯: 下の 4 頂点 + 上の 4 頂点(位置は一意 = 複製なし。UV は位置の線形 = 継ぎ目なし)。
			const uint32_t base{ static_cast<uint32_t>(mesh.vertices.size()) };
			for (uint32_t k = 0; k < 8; ++k)
			{
				const uint32_t corner{ k & 3u };
				StaticMeshVertex v{};
				v.position[0] = ox + ((corner == 1u || corner == 2u) ? kBandSide : 0.0f);
				v.position[1] = kBandY + ((k & 4u) != 0 ? kBandHeight : 0.0f);
				v.position[2] = oz + ((corner == 2u || corner == 3u) ? kBandSide : 0.0f);
				v.normal[1] = 1.0f;
				v.uv[0] = v.position[0];
				v.uv[1] = v.position[2] + v.position[1];
				mesh.vertices.push_back(v);
			}
			for (uint32_t side = 0; side < 4; ++side)
			{
				const uint32_t a{ base + side }, b{ base + ((side + 1u) & 3u) };
				mesh.indices.insert(mesh.indices.end(), { a, b, a + 4, b, b + 4, a + 4 });
			}
		}
	}
	mesh.subMeshes[0].indexCount = static_cast<uint32_t>(mesh.indices.size());
	mesh.boundsMax = Vector3f{ 32.0f * kCell, kBandY + kBandHeight, 32.0f * kCell };
	MeshletBuildDiagnostics diag{};
	BuildMeshlets(mesh, MeshletBuildOptions{ .sloppyFallback = false, .diagnostics = &diag, .pinnedVertexLock = pinned });
	ASSERT_FALSE(mesh.dagGroups.empty()) << "前提: 部品の削除で進んだグループが無い(面は固定・帯は縮約できないので、削除が無いと DAG が空)";
	uint64_t stepErrorFromPrune{ 0 };
	for (size_t L = 1; L < diag.levels.size(); ++L)
	{
		const MeshletBuildLevelDiagnostics& a{ diag.levels[L] };
		stepErrorFromPrune += a.stepErrorFromPrune;
		std::printf("[prune] L%zu groups %llu prog %llu pruned %llu stepErr simp/edge/prune/disc %llu/%llu/%llu/%llu max %.4g tris in/simp/prune %llu/%llu/%llu\n",
			L, a.groups, a.groupsProgressed, a.groupsPruned, a.stepErrorFromSimplify, a.stepErrorEdgeCapped, a.stepErrorFromPrune,
			a.stepErrorFromDiscontinuity, static_cast<double>(a.stepErrorMax), a.inputTriangles, a.simplifiedTriangles, a.prunedTriangles);
	}
	EXPECT_GT(stepErrorFromPrune, 0u) << "前提: 削除した部品の誤差が段の誤差を決めたグループが無い";
	// 帯の番号(x + z × 4)。帯でない三角形は UINT32_MAX。
	const auto bandOf{ [&](const std::array<uint32_t, 3>& t)
	{
		const float* const p{ mesh.vertices[t[0]].position };
		if (p[1] < kBandY)
		{
			return UINT32_MAX;
		}
		// 帯はピッチの [0, 0.75] を占める。0.125 ピッチ寄せて [0.125, 0.875] に収め、float の丸めで隣の帯へ落ちないようにする。
		const uint32_t bx{ static_cast<uint32_t>((p[0] - 0.05f + 0.125f * kBandPitch) / kBandPitch) };
		const uint32_t bz{ static_cast<uint32_t>((p[2] - 0.05f + 0.125f * kBandPitch) / kBandPitch) };
		return bx + bz * kBandsPerAxis;
	} };
	constexpr uint32_t kBandCount{ kBandsPerAxis * kBandsPerAxis };
	uint32_t prunedBands{ 0 };
	for (const MeshletDagGroup& group : mesh.dagGroups)
	{
		std::array<std::set<PositionKey>, kBandCount> membersPositions{};
		std::array<uint32_t, kBandCount> generatedTriangles{};
		for (const uint32_t m : group.members)
		{
			for (const std::array<uint32_t, 3>& t : ExpandTriangles(mesh, mesh.meshlets[m]))
			{
				const uint32_t band{ bandOf(t) };
				if (band != UINT32_MAX)
				{
					for (const uint32_t v : t)
					{
						membersPositions[band].insert(PositionOf(mesh, v));
					}
				}
			}
		}
		for (const uint32_t m : group.generated)
		{
			for (const std::array<uint32_t, 3>& t : ExpandTriangles(mesh, mesh.meshlets[m]))
			{
				const uint32_t band{ bandOf(t) };
				if (band != UINT32_MAX)
				{
					++generatedTriangles[band];
				}
			}
		}
		float maxChildError{ 0.0f };
		for (const uint32_t member : group.members)
		{
			maxChildError = (std::max)(maxChildError, mesh.meshletCullInfo[member].lodError);
		}
		const float stepError{ group.error - maxChildError };
		for (uint32_t band = 0; band < kBandCount; ++band)
		{
			if (membersPositions[band].empty() || generatedTriangles[band] != 0)
			{
				continue; // この帯はこのグループに無い / まだ残っている
			}
			// 帯の members 時点の半径(PruneFreeComponents と同じ式: 一意位置の重心からの最大距離)。
			double center[3]{ 0.0, 0.0, 0.0 };
			for (const PositionKey& p : membersPositions[band])
			{
				center[0] += p[0];
				center[1] += p[1];
				center[2] += p[2];
			}
			for (double& axis : center)
			{
				axis /= static_cast<double>(membersPositions[band].size());
			}
			float radius{ 0.0f };
			for (const PositionKey& p : membersPositions[band])
			{
				const double dx{ p[0] - center[0] }, dy{ p[1] - center[1] }, dz{ p[2] - center[2] };
				radius = (std::max)(radius, static_cast<float>(std::sqrt(dx * dx + dy * dy + dz * dz)));
			}
			ASSERT_GT(radius, 0.15f) << "前提: 帯の半径が辺の上限(最長辺の半分 = 0.15 m)を超えていない(縮約で縮んだ = 止まる前提が壊れた)";
			++prunedBands;
			std::printf("[prune] band %u vanished at level %u: stepError %.4g radius %.4g positions %zu\n", band, group.level, static_cast<double>(stepError),
				static_cast<double>(radius), membersPositions[band].size());
			EXPECT_GE(stepError, radius * 0.9f) << "帯(半径 " << radius << " m)が消えた段 " << group.level
				<< " のグループの段の誤差が辺の上限(0.15 m)で打ち消されている";
		}
	}
	EXPECT_GT(prunedBands, 0u) << "前提: 帯がまるごと消えたグループが無い(部品の削除が起きていない)";
}

// 法線だけで頂点が分かれたメッシュ(硬いエッジ。建物などに多い)も根まで縮む。法線の違いは継ぎ目として守らない
// (meshopt_SimplifyPermissive)ので簡約が進む。守ると根に元の三角形がほぼ全部残り、遠景でも細かいまま描く。
TEST(MeshletCookTest, DagConvergesOnHardEdgedMesh)
{
	RenderMeshData mesh{ MakeFacetedGrid(64, 1.0e9f, /*uniqueUvPerFace*/ false) };
	const size_t lod0Triangles{ mesh.indices.size() / 3 };
	BuildMeshlets(mesh);
	ASSERT_FALSE(mesh.dagGroups.empty());
	uint64_t rootTriangles{ 0 };
	for (size_t m = 0; m < mesh.meshletCullInfo.size(); ++m)
	{
		if (mesh.meshletCullInfo[m].parentError > 1.0e30f)
		{
			rootTriangles += TriCountOf(mesh.meshlets[m]);
		}
	}
	EXPECT_LE(ComputeMeshletDagMetrics(mesh).rootClusterCount, 8u) << "硬いエッジのメッシュが根まで縮まない";
	EXPECT_LT(rootTriangles * 20, lod0Triangles) << "根に残る三角形が LOD0 の 5% 以上(簡約が止まっている)";
	EXPECT_EQ(CountDagGroupsWithBoundaryMismatch(mesh), 0u);
}

// 簡約誤差の辺の長さによる上限(Docs/Design/MeshletCookQuality.md §1): 面は平らで属性(法線)だけが暴れるメッシュでは属性の誤差が
// 辺の長さを大きく超えるが、段の誤差(グループの誤差 − 子の最大)は「max(最短辺, 最長辺 / 2) の最大 × 1.0」で頭打ちになる。
// 上限を外す(min を消す)と「段の誤差 ≤ 上限」が落ち、上限が効いたグループの数も検査する(上限が緩すぎて効かない設定を見逃さない)。
TEST(MeshletCookTest, SimplifyErrorIsCappedByEdgeLength)
{
	RenderMeshData mesh{ MakeGridMesh(48, 48, 0.0f) };
	constexpr float kCell{ 0.05f };
	for (size_t i = 0; i < mesh.vertices.size(); ++i)
	{
		StaticMeshVertex& v{ mesh.vertices[i] };
		v.position[0] *= kCell;
		v.position[2] *= kCell;
		// 頂点ごとに大きく違う法線(決定的な疑似乱数)= 属性の誤差が辺(0.05)よりずっと大きい。
		const float a{ std::sin(static_cast<float>(i) * 12.9898f) };
		const float b{ std::cos(static_cast<float>(i) * 78.233f) };
		const float length{ std::sqrt(a * a + 1.0f + b * b) };
		v.normal[0] = a / length;
		v.normal[1] = 1.0f / length;
		v.normal[2] = b / length;
	}
	mesh.boundsMax = Vector3f{ 48.0f * kCell, 0.0f, 48.0f * kCell };
	// 上限は絶対単位の属性誤差の過大評価に掛けるもの。尺度不変の重み(opt-in)では属性誤差が辺より小さくなり上限が効かないので、絶対単位で見る
	// (2026-10-13 から既定も絶対単位。既定が変わってもこの前提が残るよう明示する)。
	// 法線の重みは既定(0.5)の 4 倍: 既定の重みでは段の誤差が上限のすぐ下(0.040〜0.044 対 0.05。2026-10-31 実測)に収まり上限が効かない
	// (サブメッシュ境界を全段で固定していた頃は境界の固定が簡約を苦しくして上限を超えていた = 全体 DAG で前提が弱くなった)。
	MeshletBuildOptions options{ .quadricSimplify = false, .scaleInvariantWeights = false };
	options.normalAttributeWeight = 2.0f;
	BuildMeshlets(mesh, options);
	ASSERT_FALSE(mesh.dagGroups.empty());
	uint32_t capped{ 0 };
	for (const MeshletDagGroup& group : mesh.dagGroups)
	{
		float maxChildError{ 0.0f };
		float maxEdgeSq{ 0.0f };
		for (const uint32_t member : group.members)
		{
			maxChildError = (std::max)(maxChildError, mesh.meshletCullInfo[member].lodError);
			for (const std::array<uint32_t, 3>& triangle : ExpandTriangles(mesh, mesh.meshlets[member]))
			{
				const auto lengthSq = [&](const uint32_t p, const uint32_t q)
				{
					const float* const a{ mesh.vertices[p].position };
					const float* const b{ mesh.vertices[q].position };
					return (a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]);
				};
				const float ab{ lengthSq(triangle[0], triangle[1]) };
				const float ac{ lengthSq(triangle[0], triangle[2]) };
				const float bc{ lengthSq(triangle[1], triangle[2]) };
				maxEdgeSq = (std::max)(maxEdgeSq, (std::max)((std::min)((std::min)(ab, ac), bc), (std::max)((std::max)(ab, ac), bc) / 4.0f));
			}
		}
		const float limit{ std::sqrt(maxEdgeSq) }; // × kSimplifyErrorEdgeLimit(1.0)
		const float stepError{ group.error - maxChildError };
		EXPECT_LE(stepError, limit * 1.001f + 1.0e-6f) << "段 " << group.level << " の誤差が辺の長さの上限を超える";
		capped += stepError >= limit * 0.999f ? 1u : 0u;
	}
	EXPECT_GT(capped, 0u) << "前提: 上限が効いたグループが無い(属性の誤差が辺より小さい = テストの入力が弱い)";
}

namespace
{
	// 不連続線のずれ(MeshletBoundaryPricing.md D2')をテストが自前で測る(cook の DiscontinuityDeviation とは別のデータ構造・別の書き方 =
	// 検査の独立性)。ここでは色の不連続だけ(T1 の入力に UV の継ぎ目は無い)。位置は PositionKey(float 3 つ)で同一視する。
	[[nodiscard]] std::array<uint8_t, 4> ColorOf(const RenderMeshData& mesh, const uint32_t vertex)
	{
		const StaticMeshVertexAttributes& a{ mesh.vertexAttributes[vertex] };
		return { a.color0[0], a.color0[1], a.color0[2], a.color0[3] };
	}

	// 色の不連続の辺: 位置の辺を共有する三角形のどれか 2 枚が、その辺の端点で参照する頂点の色が違う(全ての組を比べる)。
	[[nodiscard]] std::set<PositionEdge> ColorDiscontinuityEdgesOf(const RenderMeshData& mesh, const std::vector<uint32_t>& meshletIndices)
	{
		std::map<PositionEdge, std::vector<std::pair<uint32_t, uint32_t>>> uses{};
		for (const uint32_t m : meshletIndices)
		{
			for (const std::array<uint32_t, 3>& t : ExpandTriangles(mesh, mesh.meshlets[m]))
			{
				for (uint32_t e = 0; e < 3; ++e)
				{
					const uint32_t v0{ t[e] }, v1{ t[(e + 1) % 3] };
					const PositionKey p0{ PositionOf(mesh, v0) }, p1{ PositionOf(mesh, v1) };
					if (p0 == p1)
					{
						continue;
					}
					uses[MakePositionEdge(p0, p1)].push_back(p0 < p1 ? std::pair<uint32_t, uint32_t>{ v0, v1 } : std::pair<uint32_t, uint32_t>{ v1, v0 });
				}
			}
		}
		std::set<PositionEdge> result{};
		for (const auto& [edge, list] : uses)
		{
			bool differs{ false };
			for (size_t i = 1; i < list.size() && !differs; ++i)
			{
				for (size_t j = 0; j < i && !differs; ++j)
				{
					differs = ColorOf(mesh, list[i].first) != ColorOf(mesh, list[j].first) || ColorOf(mesh, list[i].second) != ColorOf(mesh, list[j].second);
				}
			}
			if (differs)
			{
				result.insert(edge);
			}
		}
		return result;
	}

	struct LineComponent final
	{
		std::set<PositionKey> points{};
		std::vector<PositionEdge> edges{};
	};

	// 端点の共有でつないだ連結成分。
	[[nodiscard]] std::vector<LineComponent> LineComponentsOf(const std::set<PositionEdge>& edges)
	{
		std::map<PositionKey, PositionKey> parent{};
		const auto find{ [&](PositionKey p)
		{
			while (parent.at(p) != p)
			{
				p = parent.at(p);
			}
			return p;
		} };
		for (const PositionEdge& e : edges)
		{
			parent.try_emplace(e.first, e.first);
			parent.try_emplace(e.second, e.second);
			const PositionKey a{ find(e.first) }, b{ find(e.second) };
			if (a != b)
			{
				parent[a] = b;
			}
		}
		std::map<PositionKey, size_t> componentOfRoot{};
		std::vector<LineComponent> components{};
		for (const PositionEdge& e : edges)
		{
			const PositionKey root{ find(e.first) };
			auto [it, inserted] = componentOfRoot.try_emplace(root, components.size());
			if (inserted)
			{
				components.emplace_back();
			}
			LineComponent& c{ components[it->second] };
			c.points.insert(e.first);
			c.points.insert(e.second);
			c.edges.push_back(e);
		}
		return components;
	}

	[[nodiscard]] double LineComponentRadius(const LineComponent& c)
	{
		double center[3]{ 0.0, 0.0, 0.0 };
		for (const PositionKey& p : c.points)
		{
			center[0] += p[0];
			center[1] += p[1];
			center[2] += p[2];
		}
		for (double& axis : center)
		{
			axis /= static_cast<double>(c.points.size());
		}
		double radius{ 0.0 };
		for (const PositionKey& p : c.points)
		{
			const double dx{ p[0] - center[0] }, dy{ p[1] - center[1] }, dz{ p[2] - center[2] };
			radius = (std::max)(radius, std::sqrt(dx * dx + dy * dy + dz * dz));
		}
		return radius;
	}

	[[nodiscard]] double PointSegmentDistance(const double p[3], const PositionEdge& s)
	{
		const double a[3]{ s.first[0], s.first[1], s.first[2] };
		const double ab[3]{ s.second[0] - a[0], s.second[1] - a[1], s.second[2] - a[2] };
		const double ap[3]{ p[0] - a[0], p[1] - a[1], p[2] - a[2] };
		const double lengthSq{ ab[0] * ab[0] + ab[1] * ab[1] + ab[2] * ab[2] };
		double t{ lengthSq > 0.0 ? (ap[0] * ab[0] + ap[1] * ab[1] + ap[2] * ab[2]) / lengthSq : 0.0 };
		t = (std::min)(1.0, (std::max)(0.0, t));
		const double d[3]{ ap[0] - t * ab[0], ap[1] - t * ab[1], ap[2] - t * ab[2] };
		return std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
	}

	// 成分の標本(端点と辺の中点)から線分の集合までの距離の最大。
	[[nodiscard]] double LineSampleDistance(const LineComponent& from, const std::vector<PositionEdge>& segments)
	{
		std::vector<std::array<double, 3>> samples{};
		for (const PositionKey& p : from.points)
		{
			samples.push_back({ p[0], p[1], p[2] });
		}
		for (const PositionEdge& e : from.edges)
		{
			samples.push_back({ 0.5 * (e.first[0] + e.second[0]), 0.5 * (e.first[1] + e.second[1]), 0.5 * (e.first[2] + e.second[2]) });
		}
		double worst{ 0.0 };
		for (const std::array<double, 3>& s : samples)
		{
			double nearest{ DBL_MAX };
			for (const PositionEdge& segment : segments)
			{
				nearest = (std::min)(nearest, PointSegmentDistance(s.data(), segment));
			}
			worst = (std::max)(worst, nearest);
		}
		return worst;
	}

	// D2' の規則: 端点を共有する成分どうしを対応させ、対応があれば頭打ちなしの標本距離、入力の成分に対応が無ければ半径、
	// 出力の成分に対応が無ければ入力の全辺までの距離(入力に辺が無ければ半径)。
	[[nodiscard]] double LineDeviationOf(const std::set<PositionEdge>& input, const std::set<PositionEdge>& output)
	{
		const std::vector<LineComponent> in{ LineComponentsOf(input) };
		const std::vector<LineComponent> out{ LineComponentsOf(output) };
		const auto correspondingEdges{ [](const LineComponent& c, const std::vector<LineComponent>& others)
		{
			std::vector<PositionEdge> edges{};
			for (const LineComponent& o : others)
			{
				const bool shares{ std::any_of(c.points.begin(), c.points.end(), [&](const PositionKey& p) { return o.points.contains(p); }) };
				if (shares)
				{
					edges.insert(edges.end(), o.edges.begin(), o.edges.end());
				}
			}
			return edges;
		} };
		double worst{ 0.0 };
		for (const LineComponent& c : in)
		{
			const std::vector<PositionEdge> targets{ correspondingEdges(c, out) };
			worst = (std::max)(worst, targets.empty() ? LineComponentRadius(c) : LineSampleDistance(c, targets));
		}
		const std::vector<PositionEdge> allInput(input.begin(), input.end());
		for (const LineComponent& c : out)
		{
			const std::vector<PositionEdge> targets{ correspondingEdges(c, in) };
			if (!targets.empty())
			{
				worst = (std::max)(worst, LineSampleDistance(c, targets));
			}
			else
			{
				worst = (std::max)(worst, allInput.empty() ? LineComponentRadius(c) : LineSampleDistance(c, allInput));
			}
		}
		return worst;
	}

	// T1 の入力(下の DiscontinuityDeviationEntersStepError の説明): 平らな格子(cells × cells、セル kColorIslandCell)の中央に閉じた島
	// (セル [islandMin, islandMax) の正方形。既定 64 格子の 6×6)を置き、島の内側だけ頂点カラーを小さく変える(境界の位置は共有し属性だけ違う
	// 複製 = 継ぎ目)。頂点 [0, (cells + 1)²) は格子の頂点(index = z × (cells + 1) + x)、その後ろが島の輪の複製。
	constexpr float kColorIslandCell{ 0.05f };
	[[nodiscard]] RenderMeshData MakeColorIslandGrid(const uint32_t cells = 64, const uint32_t islandMin = 29, const uint32_t islandMax = 35)
	{
		constexpr float kCell{ kColorIslandCell };
		constexpr uint8_t kOutsideGray{ 128 };
		constexpr uint8_t kInsideGray{ 154 };
		RenderMeshData mesh{};
		const auto setColor{ [&](StaticMeshVertexAttributes& a, const uint8_t gray) { a.color0[0] = gray; a.color0[1] = gray; a.color0[2] = gray; a.color0[3] = 255; } };
		for (uint32_t z = 0; z <= cells; ++z)
		{
			for (uint32_t x = 0; x <= cells; ++x)
			{
				StaticMeshVertex v{};
				v.position[0] = static_cast<float>(x) * kCell;
				v.position[2] = static_cast<float>(z) * kCell;
				v.normal[1] = 1.0f;
				v.uv[0] = static_cast<float>(x) / static_cast<float>(cells);
				v.uv[1] = static_cast<float>(z) / static_cast<float>(cells);
				mesh.vertices.push_back(v);
				StaticMeshVertexAttributes a{};
				// 島の内側(境界の輪を除く)は内側の色。輪は外側の色のまま(島の三角形は内側の色の複製を使う)。
				const bool interior{ x > islandMin && x < islandMax && z > islandMin && z < islandMax };
				setColor(a, interior ? kInsideGray : kOutsideGray);
				mesh.vertexAttributes.push_back(a);
			}
		}
		const auto vertexAt{ [&](const uint32_t x, const uint32_t z) { return z * (cells + 1) + x; } };
		std::map<uint32_t, uint32_t> duplicateOf{};
		const auto islandVertexAt{ [&](const uint32_t x, const uint32_t z)
		{
			const uint32_t original{ vertexAt(x, z) };
			const bool ring{ x == islandMin || x == islandMax || z == islandMin || z == islandMax };
			if (!ring)
			{
				return original;
			}
			auto [it, inserted] = duplicateOf.emplace(original, static_cast<uint32_t>(mesh.vertices.size()));
			if (inserted)
			{
				mesh.vertices.push_back(mesh.vertices[original]);
				StaticMeshVertexAttributes a{};
				setColor(a, kInsideGray);
				mesh.vertexAttributes.push_back(a);
			}
			return it->second;
		} };
		for (uint32_t z = 0; z < cells; ++z)
		{
			for (uint32_t x = 0; x < cells; ++x)
			{
				const bool island{ x >= islandMin && x < islandMax && z >= islandMin && z < islandMax };
				const auto corner{ [&](const uint32_t cx, const uint32_t cz) { return island ? islandVertexAt(cx, cz) : vertexAt(cx, cz); } };
				const uint32_t i00{ corner(x, z) }, i10{ corner(x + 1, z) }, i01{ corner(x, z + 1) }, i11{ corner(x + 1, z + 1) };
				mesh.indices.insert(mesh.indices.end(), { i00, i01, i10, i10, i01, i11 });
			}
		}
		EXPECT_EQ(duplicateOf.size(), 4u * (islandMax - islandMin)) << "島の境界の輪の頂点数(既定 7 × 4 − 4)";
		mesh.subMeshes.push_back(StaticMeshSubMesh{ .firstIndex = 0, .indexCount = static_cast<uint32_t>(mesh.indices.size()), .materialSlot = 0 });
		mesh.vertexAttributeFlags = kMeshVertexAttributeColor0;
		mesh.boundsMin = Vector3f{ 0.0f, 0.0f, 0.0f };
		mesh.boundsMax = Vector3f{ static_cast<float>(cells) * kCell, 0.0f, static_cast<float>(cells) * kCell };
		return mesh;
	}

	// グループの段の誤差(グループの誤差 − 子の最大)。
	// 段の誤差 = グループの誤差 − 子の最大。和で積む cook(groupErrorMax = false)でだけ段の誤差そのもの。max で積む既定(§99)では
	// 「段の誤差が子の最大を超えた分」(0 以上・段の誤差以下)になる = 上限の検査には使えるが、下限の検査には和で積む設定を渡す。
	[[nodiscard]] float GroupStepErrorOf(const RenderMeshData& mesh, const MeshletDagGroup& group)
	{
		float maxChildError{ 0.0f };
		for (const uint32_t member : group.members)
		{
			maxChildError = (std::max)(maxChildError, mesh.meshletCullInfo[member].lodError);
		}
		return group.error - maxChildError;
	}

	// グループの入力(子クラスタの三角形)の辺の長さの上限 = 三角形ごとの max(最短辺, 最長辺 / 2) の最大(BuildMeshlets.cpp の ErrorEdgeLimit と
	// 同じ量。kSimplifyErrorEdgeLimit = 1.0)。
	[[nodiscard]] float GroupEdgeLimitOf(const RenderMeshData& mesh, const MeshletDagGroup& group)
	{
		float maxEdgeSq{ 0.0f };
		for (const uint32_t member : group.members)
		{
			for (const std::array<uint32_t, 3>& triangle : ExpandTriangles(mesh, mesh.meshlets[member]))
			{
				const auto lengthSq = [&](const uint32_t p, const uint32_t q)
				{
					const float* const a{ mesh.vertices[p].position };
					const float* const b{ mesh.vertices[q].position };
					return (a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]);
				};
				const float ab{ lengthSq(triangle[0], triangle[1]) };
				const float ac{ lengthSq(triangle[0], triangle[2]) };
				const float bc{ lengthSq(triangle[1], triangle[2]) };
				maxEdgeSq = (std::max)(maxEdgeSq, (std::max)((std::min)((std::min)(ab, ac), bc), (std::max)((std::max)(ab, ac), bc) / 4.0f));
			}
		}
		return std::sqrt(maxEdgeSq);
	}
}

// 不連続線のずれが段の誤差の下限に入る(MeshletBoundaryPricing.md D2'。T1)。平らな格子(セル 0.05 m = 尺度不変の重みの基準辺 → 色の重み
// は 0.5 のまま)の中央に閉じた島(6×6 セル。開いた縁に触れない)を置き、島の内側だけ頂点カラーを小さく変える(全チャネル +26/255 ≈ 0.1。
// 境界の位置は共有し属性だけ違う複製 = 継ぎ目)。板を 2 分する直線だと両端が開いた縁に当たり(Fringe)継ぎ目が最後まで残りうるので島にする。
// 継ぎ目は固定しない(D1)ので Permissive は境界に沿って(費用 0 で)角を切り、島は段ごとに縮んで最後は消える。色差 0.1 の属性の費用
// (≈ 0.008 m)は 1 セルのずれ(角切りで 0.035 m)より小さいので、段の誤差を決めるのは不連続線のずれ = max(…, discontinuityDeviation) を
// 外すと落ちる。各グループで、テストが自前で測った色の不連続線の二方向の標本距離 d(members ↔ generated)について、d > 0 なら
// 段の誤差(グループの誤差 − 子の最大)≥ d × 0.9。前提: d > 0 のグループが 1 つ以上ある(無ければ島が全段で動いていない)。
// sloppy は切る(通常経路の出力を見る)。全段で外周一致(継ぎ目を固定しなくても水密)。
TEST(MeshletCookTest, DiscontinuityDeviationEntersStepError)
{
	RenderMeshData mesh{ MakeColorIslandGrid() };
	ASSERT_FALSE(::testing::Test::HasFailure()) << "入力の前提(島の輪の頂点数)";
	// 段の誤差の形を明示する(既定が後で変わってもこの検査が残るように): 不連続線のずれはそのまま下限(Full)、色の重みは 0.5(尺度不変の基準辺 = セル)。
	// 誤差は和で積む(groupErrorMax = false): この検査は「段の誤差 = グループの誤差 − 子の最大」で段の誤差を取り出すので、max で積む既定(§99)では成り立たない。
	BuildMeshlets(mesh, MeshletBuildOptions{ .sloppyFallback = false, .scaleInvariantWeights = true, .colorAttributeWeight = 0.5f,
		.discontinuityBound = MeshletDiscontinuityBound::Full, .groupErrorMax = false });
	ASSERT_FALSE(mesh.dagGroups.empty());
	EXPECT_EQ(CountDagGroupsWithBoundaryMismatch(mesh), 0u) << "継ぎ目を固定しない簡約でグループの外周が変わった(ひび割れ)";
	uint32_t movedGroups{ 0 };
	double maxDeviation{ 0.0 };
	for (size_t g = 0; g < mesh.dagGroups.size(); ++g)
	{
		const MeshletDagGroup& group{ mesh.dagGroups[g] };
		const std::set<PositionEdge> input{ ColorDiscontinuityEdgesOf(mesh, group.members) };
		const std::set<PositionEdge> output{ ColorDiscontinuityEdgesOf(mesh, group.generated) };
		if (input.empty() && output.empty())
		{
			continue;
		}
		const double d{ LineDeviationOf(input, output) };
		if (d <= 0.0)
		{
			continue;
		}
		++movedGroups;
		maxDeviation = (std::max)(maxDeviation, d);
		float maxChildError{ 0.0f };
		for (const uint32_t member : group.members)
		{
			maxChildError = (std::max)(maxChildError, mesh.meshletCullInfo[member].lodError);
		}
		const float stepError{ group.error - maxChildError };
		EXPECT_GE(static_cast<double>(stepError), d * 0.9) << "グループ " << g << "(段 " << group.level << ")の段の誤差が不連続線のずれ " << d
			<< "(入力の辺 " << input.size() << " / 出力の辺 " << output.size() << ")より小さい";
	}
	std::printf("[discontinuity] 色の境界が動いた / 消えたグループ %u、ずれの最大 %.4f m(セル %.3f m)\n", movedGroups, maxDeviation, static_cast<double>(kColorIslandCell));
	EXPECT_GT(movedGroups, 0u) << "前提: 色の境界が動いた / 消えたグループが無い(島が全段で動いていない)";
}

// 不連続線のずれの下限の切り替え(MeshletBuildOptions::discontinuityBound。MeshletCookQuality.md §13.3 の実験 3)。同じ入力を
// Full / EdgeCapped / Off で cook して比べる。入力は 2 つ: (a) T1 と同じ島の格子(島は段ごとに 1〜2 セルずつ縮む = ずれは辺の上限以下)、
// (b) 小さい格子(16 × 16)の中央の 3×3 セルの色の島で、島の位置以外を全部固定したもの(pinnedVertexLock)。(b) の簡約は島の中でしか進めず、
// 目標(半分)に届かないまま島を潰しきる = 不連続線が消え、ずれ = 島の輪の半径(≈ 0.106 m)> 辺の上限(セル 0.05 m)= 頭打ちが効く入力。
// (1) 簡約の結果(クラスタ・三角形・グループの構成)は 3 つとも同じ(切り替えは誤差の値だけ)。
// (2) Off: 段の誤差 ≤ Full。テストが自前で測った不連続線のずれ d > 0 のグループのうち、段の誤差 < d × 0.9 のものがある(= ずれが下限に
//     入っていない。T1 の前提 = 色の属性の費用 ≈ 0.008 m < 1 セルのずれ)。診断の stepErrorFromDiscontinuity は全段 0(Full は > 0)。
// (3) EdgeCapped: 段の誤差 = max(Off の段の誤差, min(Full の段の誤差, 辺の上限 E))。cook の式 stepError = max(A, min(ずれ, E))、A = Off の段の誤差、
//     Full = max(A, ずれ) から導ける恒等式(E = グループの入力三角形の辺の長さの上限 = GroupEdgeLimitOf)。前提: Full の段の誤差が E を超える
//     グループがある(無ければ頭打ちを検査できない。(b) が作る)。
// Off を Full と同じ式にすると (2) が、EdgeCapped を Full / Off と同じ式にすると (3) が落ちる。
TEST(MeshletCookTest, DiscontinuityBoundOptionsChangeOnlyStepError)
{
	struct Input final
	{
		const char* name;
		uint32_t cells;
		uint32_t islandMin;
		uint32_t islandMax;
		bool pinOutsideIsland;
	};
	const Input inputs[]{
		{ "island 64 (T1)", 64, 29, 35, false },
		{ "pinned island 16", 16, 6, 9, true },
	};
	uint32_t totalOffBelowDeviation{ 0 };
	uint32_t totalFullAboveEdgeLimit{ 0 };
	uint32_t totalCappedLowered{ 0 };
	for (const Input& input : inputs)
	{
		SCOPED_TRACE(input.name);
		const auto cook{ [&](const MeshletDiscontinuityBound bound, MeshletBuildDiagnostics& diagnostics)
		{
			RenderMeshData mesh{ MakeColorIslandGrid(input.cells, input.islandMin, input.islandMax) };
			std::vector<unsigned char> pinned{};
			if (input.pinOutsideIsland)
			{
				// 格子の頂点のうち島の正方形(輪を含む)の外を固定する。輪の複製(格子の頂点の後ろ)は固定しない。
				pinned.assign(mesh.vertices.size(), 0);
				for (uint32_t z = 0; z <= input.cells; ++z)
				{
					for (uint32_t x = 0; x <= input.cells; ++x)
					{
						const bool inside{ x >= input.islandMin && x <= input.islandMax && z >= input.islandMin && z <= input.islandMax };
						pinned[z * (input.cells + 1) + x] = inside ? static_cast<unsigned char>(0) : static_cast<unsigned char>(meshopt_SimplifyVertex_Lock);
					}
				}
			}
			// 誤差は和で積む(groupErrorMax = false): 段の誤差をグループの誤差 − 子の最大で取り出す検査(§99 の既定 = max では取り出せない)。
			BuildMeshlets(mesh, MeshletBuildOptions{ .sloppyFallback = false, .diagnostics = &diagnostics, .scaleInvariantWeights = true,
				.colorAttributeWeight = 0.5f, .discontinuityBound = bound, .groupErrorMax = false, .pinnedVertexLock = pinned });
			return mesh;
		} };
		MeshletBuildDiagnostics fullDiag{}, cappedDiag{}, offDiag{};
		const RenderMeshData full{ cook(MeshletDiscontinuityBound::Full, fullDiag) };
		const RenderMeshData capped{ cook(MeshletDiscontinuityBound::EdgeCapped, cappedDiag) };
		const RenderMeshData off{ cook(MeshletDiscontinuityBound::Off, offDiag) };
		ASSERT_EQ(full.vertices.size(), (input.cells + 1u) * (input.cells + 1u) + 4u * (input.islandMax - input.islandMin)) << "入力の前提(島の輪の複製の数)";
		ASSERT_FALSE(full.dagGroups.empty());

		// (1) 簡約の結果は同じ(違えば以下のグループごとの比較が成り立たないので、この入力はここで打ち切る)。
		bool sameSimplification{ true };
		for (const RenderMeshData* const other : { &capped, &off })
		{
			sameSimplification = sameSimplification && other->meshlets.size() == full.meshlets.size()
				&& std::memcmp(other->meshlets.data(), full.meshlets.data(), full.meshlets.size() * sizeof(StaticMeshMeshlet)) == 0
				&& other->meshletVertices == full.meshletVertices && other->meshletTriangles == full.meshletTriangles
				&& other->dagGroups.size() == full.dagGroups.size();
			for (size_t g = 0; sameSimplification && g < full.dagGroups.size(); ++g)
			{
				sameSimplification = other->dagGroups[g].members == full.dagGroups[g].members && other->dagGroups[g].generated == full.dagGroups[g].generated;
			}
		}
		if (!sameSimplification)
		{
			ADD_FAILURE() << "下限の切り替えで簡約の結果(クラスタ・三角形・グループの構成)が変わった";
			continue;
		}

		const auto discontinuityDecided{ [](const MeshletBuildDiagnostics& diagnostics)
		{
			uint64_t count{ 0 };
			for (const MeshletBuildLevelDiagnostics& level : diagnostics.levels)
			{
				count += level.stepErrorFromDiscontinuity;
			}
			return count;
		} };
		EXPECT_GT(discontinuityDecided(fullDiag), 0u) << "前提: Full で不連続線のずれが段の誤差を決めたグループが無い";
		EXPECT_EQ(discontinuityDecided(offDiag), 0u) << "Off なのに不連続線のずれが段の誤差を決めた";

		uint32_t offBelowDeviation{ 0 };
		uint32_t movedGroups{ 0 };
		uint32_t fullAboveEdgeLimit{ 0 };
		uint32_t cappedLowered{ 0 };
		float maxFullOverEdge{ 0.0f };
		for (size_t g = 0; g < full.dagGroups.size(); ++g)
		{
			const float stepFull{ GroupStepErrorOf(full, full.dagGroups[g]) };
			const float stepCapped{ GroupStepErrorOf(capped, capped.dagGroups[g]) };
			const float stepOff{ GroupStepErrorOf(off, off.dagGroups[g]) };
			const float edgeLimit{ GroupEdgeLimitOf(full, full.dagGroups[g]) };
			const float tolerance{ 1.0e-5f + 1.0e-4f * stepFull };
			EXPECT_LE(stepOff, stepFull + tolerance) << "グループ " << g << ": Off の段の誤差が Full より大きい";
			const float expectedCapped{ (std::max)(stepOff, (std::min)(stepFull, edgeLimit)) };
			EXPECT_NEAR(stepCapped, expectedCapped, tolerance) << "グループ " << g << "(段 " << full.dagGroups[g].level << "): EdgeCapped の段の誤差が "
				<< "max(Off " << stepOff << ", min(Full " << stepFull << ", 辺の上限 " << edgeLimit << "))と違う";
			fullAboveEdgeLimit += stepFull > edgeLimit * 1.01f ? 1u : 0u;
			cappedLowered += stepCapped < stepFull - tolerance ? 1u : 0u;
			if (edgeLimit > 0.0f)
			{
				maxFullOverEdge = (std::max)(maxFullOverEdge, stepFull / edgeLimit);
			}
			const std::set<PositionEdge> inputLines{ ColorDiscontinuityEdgesOf(off, off.dagGroups[g].members) };
			const std::set<PositionEdge> outputLines{ ColorDiscontinuityEdgesOf(off, off.dagGroups[g].generated) };
			if (inputLines.empty() && outputLines.empty())
			{
				continue;
			}
			const double d{ LineDeviationOf(inputLines, outputLines) };
			if (d > 0.0)
			{
				++movedGroups;
				offBelowDeviation += static_cast<double>(stepOff) < d * 0.9 ? 1u : 0u;
			}
		}
		std::printf("[discontinuity-bound] %s: groups %zu、色の境界が動いた %u(うち Off の段の誤差 < ずれ × 0.9: %u)/ Full の段の誤差 > 辺の上限 %u"
			"(Full ÷ 上限の最大 %.3f)/ EdgeCapped で下がった %u\n", input.name, full.dagGroups.size(), movedGroups, offBelowDeviation,
			fullAboveEdgeLimit, static_cast<double>(maxFullOverEdge), cappedLowered);
		EXPECT_GT(movedGroups, 0u) << "前提: 色の境界が動いた / 消えたグループが無い";
		totalOffBelowDeviation += offBelowDeviation;
		totalFullAboveEdgeLimit += fullAboveEdgeLimit;
		totalCappedLowered += cappedLowered;
	}
	EXPECT_GT(totalOffBelowDeviation, 0u) << "Off でも段の誤差が不連続線のずれ以上(ずれが下限に入っている)";
	EXPECT_GT(totalFullAboveEdgeLimit, 0u) << "前提: Full の段の誤差が辺の上限を超えるグループが無い(頭打ちを検査できない入力)";
	EXPECT_GT(totalCappedLowered, 0u) << "EdgeCapped で段の誤差が下がったグループが無い(頭打ちが効いていない)";
}

namespace
{
	// 1 種類の属性だけ頂点ごとに決定的な疑似乱数にした平らな格子(セル 1 m、起伏なし = 位置の誤差は lib の下限だけ)。
	// 追加の頂点属性(色・UV1)を持たせると簡約は法線 + UV0 + 色 + UV1 の別配列の経路、持たせなければ StaticMeshVertex を直接指す経路を通る。
	enum class RandomAttribute : uint8_t
	{
		Normal,
		Uv0,
		Color,
		Uv1,
	};
	[[nodiscard]] RenderMeshData MakeRandomAttributeGrid(const RandomAttribute random, const bool extendedAttributes)
	{
		RenderMeshData mesh{ MakeGridMesh(32, 32, 0.0f) };
		const auto hash{ [](const size_t i, const float k)
		{
			const float s{ std::sin(static_cast<float>(i) * k) * 43758.5453f };
			return s - std::floor(s);
		} };
		if (extendedAttributes)
		{
			mesh.vertexAttributes.resize(mesh.vertices.size());
			mesh.vertexAttributeFlags = kMeshVertexAttributeColor0 | kMeshVertexAttributeUv1;
		}
		for (size_t i = 0; i < mesh.vertices.size(); ++i)
		{
			StaticMeshVertex& v{ mesh.vertices[i] };
			switch (random)
			{
			case RandomAttribute::Normal:
			{
				const float a{ hash(i, 12.9898f) * 2.0f - 1.0f };
				const float b{ hash(i, 78.233f) * 2.0f - 1.0f };
				const float length{ std::sqrt(a * a + 1.0f + b * b) };
				v.normal[0] = a / length;
				v.normal[1] = 1.0f / length;
				v.normal[2] = b / length;
				break;
			}
			case RandomAttribute::Uv0:
				v.uv[0] = hash(i, 12.9898f);
				v.uv[1] = hash(i, 78.233f);
				break;
			case RandomAttribute::Color:
				for (uint32_t c = 0; c < 4; ++c)
				{
					mesh.vertexAttributes[i].color0[c] = static_cast<uint8_t>(hash(i, 12.9898f + static_cast<float>(c) * 7.0f) * 255.0f);
				}
				break;
			case RandomAttribute::Uv1:
				mesh.vertexAttributes[i].uv1[0] = hash(i, 12.9898f);
				mesh.vertexAttributes[i].uv1[1] = hash(i, 78.233f);
				break;
			}
		}
		return mesh;
	}

	[[nodiscard]] float MaxGroupStepErrorOf(const RenderMeshData& mesh)
	{
		float worst{ 0.0f };
		for (const MeshletDagGroup& group : mesh.dagGroups)
		{
			worst = (std::max)(worst, GroupStepErrorOf(mesh, group));
		}
		return worst;
	}
}

// 属性の重みの欄(MeshletBuildOptions の normal / uv0 / color / uv1AttributeWeight。MeshletCookQuality.md §13.1 A1)が簡約のその属性に届く。
// 1 種類の属性だけ疑似乱数にした平らな格子を、(a) 重みを全部 0、(b) その属性の重みだけ 0.5(他 0)、(c) その属性の重みだけ 0(他 0.5)で cook し、
// 段の誤差の最大が (b) で (a) の 10 倍以上、(c) で (a) の 2 倍以下になる(他の属性は一定 / 一次なので重みを付けても誤差が出ない)。
// 欄を別の属性へ配線する・固定値のままにすると (c) が、欄が届かないと (b) が落ちる。法線と UV0 は追加の頂点属性の有無の 2 経路で見る。
// 絶対単位の重み(scaleInvariantWeights = false)・不連続線の項なし(Off。継ぎ目は無い)・sloppy なし。辺の上限(セル 1 m)は (a) の下限より十分大きい。
TEST(MeshletCookTest, AttributeWeightOptionsReachSimplifier)
{
	struct Case final
	{
		const char* name;
		RandomAttribute random;
		bool extended;
	};
	const Case cases[]{
		{ "normal / plain", RandomAttribute::Normal, false },
		{ "uv0 / plain", RandomAttribute::Uv0, false },
		{ "normal / extended", RandomAttribute::Normal, true },
		{ "uv0 / extended", RandomAttribute::Uv0, true },
		{ "color / extended", RandomAttribute::Color, true },
		{ "uv1 / extended", RandomAttribute::Uv1, true },
	};
	const auto cookWith{ [](const Case& c, const std::array<float, 4>& weights)
	{
		RenderMeshData mesh{ MakeRandomAttributeGrid(c.random, c.extended) };
		BuildMeshlets(mesh, MeshletBuildOptions{ .sloppyFallback = false, .scaleInvariantWeights = false,
			.normalAttributeWeight = weights[0], .uv0AttributeWeight = weights[1], .colorAttributeWeight = weights[2], .uv1AttributeWeight = weights[3],
			.discontinuityBound = MeshletDiscontinuityBound::Off });
		EXPECT_FALSE(mesh.dagGroups.empty());
		return MaxGroupStepErrorOf(mesh);
	} };
	for (const Case& c : cases)
	{
		SCOPED_TRACE(c.name);
		const size_t slot{ static_cast<size_t>(c.random) };
		std::array<float, 4> only{ 0.0f, 0.0f, 0.0f, 0.0f };
		only[slot] = 0.5f;
		std::array<float, 4> allBut{ 0.5f, 0.5f, 0.5f, 0.5f };
		allBut[slot] = 0.0f;
		const float zero{ cookWith(c, { 0.0f, 0.0f, 0.0f, 0.0f }) };
		const float withOnly{ cookWith(c, only) };
		const float withAllBut{ cookWith(c, allBut) };
		std::printf("[attr-weight] %s: 段の誤差の最大 重み 0 → %.6g / この属性だけ 0.5 → %.6g / この属性だけ 0 → %.6g\n",
			c.name, static_cast<double>(zero), static_cast<double>(withOnly), static_cast<double>(withAllBut));
		EXPECT_GT(withOnly, (std::max)(zero, 1.0e-6f) * 10.0f) << "この属性の重みの欄が簡約に届いていない";
		EXPECT_LE(withAllBut, zero * 2.0f + 1.0e-6f) << "この属性の重みを 0 にしても属性の誤差が出る(欄が別の属性へ配線されている?)";
	}
}

// simplifyErrorClamped(meshopt_SimplifyErrorClamped。MeshletCookQuality.md §7 E5 / §13.1 A2)が簡約に届く。法線を疑似乱数にした平らな格子
// (属性の誤差が位置の誤差を桁違いに上回る = クランプが効く入力)を、重み 1.0(絶対単位)で ErrorClamped なし / ありの 2 回 cook し、結果
// (段の誤差か三角形)が違う。欄が meshopt の flags に届かないと同じになって落ちる。meshoptimizer 1.3 未満のヘッダでは検査しない(付けられない)。
TEST(MeshletCookTest, SimplifyErrorClampedOptionReachesSimplifier)
{
#if MESHOPTIMIZER_VERSION >= 1030
	const auto cookWith{ [](const bool clamped)
	{
		RenderMeshData mesh{ MakeRandomAttributeGrid(RandomAttribute::Normal, false) };
		BuildMeshlets(mesh, MeshletBuildOptions{ .sloppyFallback = false, .scaleInvariantWeights = false, .normalAttributeWeight = 1.0f,
			.discontinuityBound = MeshletDiscontinuityBound::Off, .simplifyErrorClamped = clamped });
		return mesh;
	} };
	const RenderMeshData plain{ cookWith(false) };
	const RenderMeshData clamped{ cookWith(true) };
	ASSERT_FALSE(plain.dagGroups.empty());
	ASSERT_FALSE(clamped.dagGroups.empty());
	bool sameErrors{ plain.meshletCullInfo.size() == clamped.meshletCullInfo.size() };
	for (size_t m = 0; sameErrors && m < plain.meshletCullInfo.size(); ++m)
	{
		sameErrors = plain.meshletCullInfo[m].lodError == clamped.meshletCullInfo[m].lodError;
	}
	const bool sameTriangles{ plain.meshletTriangles == clamped.meshletTriangles && plain.meshletVertices == clamped.meshletVertices };
	std::printf("[error-clamped] 段の誤差の最大 なし %.6g / あり %.6g、三角形の列 %s\n", static_cast<double>(MaxGroupStepErrorOf(plain)),
		static_cast<double>(MaxGroupStepErrorOf(clamped)), sameTriangles ? "同じ" : "違う");
	EXPECT_FALSE(sameErrors && sameTriangles) << "simplifyErrorClamped を立てても結果が変わらない(meshopt の flags に届いていない)";
#else
	GTEST_FAIL() << "meshoptimizer 1.3 未満 = meshopt_SimplifyErrorClamped が無い(simplifyErrorClamped は BuildMeshlets が警告して付けない)";
#endif
}

// 属性の飛びが meshoptimizer の返り値(result_error)に入る(MeshletBoundaryPricing.md D2 = lib の確認。T1b)。平らな 8×8 の板の外周を Lock
// (縁の拘束二次形式の角切りで位置の誤差が出ないように)し、内側の頂点に決定的な疑似乱数の頂点カラー(勾配 ≠ 0 = どの縮約も補間を変える)を
// 与えて meshopt_simplifyWithAttributes(ErrorAbsolute | Permissive、目標 = 半分)に直接掛ける。同じ入力・同じ目標で色の重みだけ変える。
// 実機(Zen の meshoptimizer 1.3 の lib)では平らな板の内側の縮約でも result_error は 0 にならず、属性なしの meshopt_simplify で 3.16e-4
// (= √1e-7。板の一辺 8 m)、重み 0 の属性つきで 3.87e-4 が返る(lib の下限。Permissive / Lock の有無で変わらない = 切り分けの印字)。
// そこで検査は「重み 0 は属性なしの 2 倍以下(属性の経路は何も足さない)」「重み 0.5 は属性なしの 100 倍以上(属性の飛びが入る)」にする
// (実測: 重み 0.5 → 1.22)。色の重みを 0 にすると落ちる。落ちたら lib が upstream と別ビルド(§8)。
// 塗り分け(三角形内で一定の色)では線に沿う縮約が費用 0 で半減できるので、この検査の入力には使えない(D2 / D7)。
TEST(MeshletCookTest, MeshoptAttributeErrorEntersResultError)
{
	constexpr uint32_t kCells{ 8 };
	std::vector<float> positions{};
	std::vector<float> colors{};
	std::vector<unsigned char> lock{};
	for (uint32_t z = 0; z <= kCells; ++z)
	{
		for (uint32_t x = 0; x <= kCells; ++x)
		{
			positions.insert(positions.end(), { static_cast<float>(x), 0.0f, static_cast<float>(z) });
			const uint32_t i{ z * (kCells + 1) + x };
			const auto hash{ [i](const float k) { const float s{ std::sin(static_cast<float>(i) * k) * 43758.5453f }; return s - std::floor(s); } };
			colors.insert(colors.end(), { hash(12.9898f), hash(78.233f), hash(37.719f) });
			lock.push_back(x == 0 || x == kCells || z == 0 || z == kCells ? static_cast<unsigned char>(meshopt_SimplifyVertex_Lock) : static_cast<unsigned char>(0));
		}
	}
	std::vector<uint32_t> indices{};
	for (uint32_t z = 0; z < kCells; ++z)
	{
		for (uint32_t x = 0; x < kCells; ++x)
		{
			const uint32_t i00{ z * (kCells + 1) + x }, i10{ i00 + 1 }, i01{ i00 + kCells + 1 }, i11{ i01 + 1 };
			indices.insert(indices.end(), { i00, i01, i10, i10, i01, i11 });
		}
	}
	const size_t vertexCount{ positions.size() / 3 };
	const auto resultErrorWith{ [&](const float weight, const uint32_t flags, const bool withLock, const bool withAttributes)
	{
		const float weights[3]{ weight, weight, weight };
		std::vector<uint32_t> destination(indices.size(), 0u);
		float error{ -1.0f };
		const size_t resultCount{ withAttributes
			? meshopt_simplifyWithAttributes(destination.data(), indices.data(), indices.size(),
				positions.data(), vertexCount, 3 * sizeof(float), colors.data(), 3 * sizeof(float), weights, 3, withLock ? lock.data() : nullptr,
				indices.size() / 2, FLT_MAX, flags, &error)
			: meshopt_simplify(destination.data(), indices.data(), indices.size(),
				positions.data(), vertexCount, 3 * sizeof(float), indices.size() / 2, FLT_MAX, flags, &error) };
		EXPECT_LE(resultCount, indices.size() / 2) << "目標(半分)に届いていない(重み " << weight << ")";
		return error;
	} };
	constexpr uint32_t kFlags{ meshopt_SimplifyErrorAbsolute | meshopt_SimplifyPermissive };
	const float withColor{ resultErrorWith(0.5f, kFlags, true, true) };
	const float withoutColor{ resultErrorWith(0.0f, kFlags, true, true) };
	const float noAttributes{ resultErrorWith(0.0f, kFlags, true, false) };
	std::printf("[meshopt-attr] result_error: 色の重み 0.5 → %.6g / 重み 0 → %.6g / 属性なし → %.6g\n",
		static_cast<double>(withColor), static_cast<double>(withoutColor), static_cast<double>(noAttributes));
	// 切り分け用の印字(検査しない): Permissive なし / 属性なし・Permissive なし / 外周の Lock なし。
	std::printf("[meshopt-attr] 切り分け: 重み 0・Permissive なし → %.6g / 属性なし・Permissive なし → %.6g / 重み 0・Lock なし → %.6g\n",
		static_cast<double>(resultErrorWith(0.0f, meshopt_SimplifyErrorAbsolute, true, true)),
		static_cast<double>(resultErrorWith(0.0f, meshopt_SimplifyErrorAbsolute, true, false)),
		static_cast<double>(resultErrorWith(0.0f, kFlags, false, true)));
	EXPECT_GE(noAttributes, 0.0f);
	EXPECT_LT(noAttributes, 1.0e-3f) << "平らな板の内側の縮約で位置の誤差が出ている(外周の Lock が効いていない?)";
	EXPECT_LE(withoutColor, noAttributes * 2.0f + 1.0e-6f) << "重み 0 の属性が result_error に入っている";
	EXPECT_GT(withColor, noAttributes * 100.0f) << "属性の飛びが result_error に入っていない(lib が upstream と別ビルド?)";
}

// 計測(合否なし。MeshletCookQuality.md §13.1 A1 注 = 属性誤差の単位の確認): T1b と同じ板(8×8 セル、外周 Lock、内側の頂点に決定的な疑似乱数の
// 頂点カラー、ErrorAbsolute | Permissive、目標 = 半分)で、meshopt_simplifyWithAttributes の result_error が何に比例するかを印字する。
// - 板の一辺の倍率 s(辺長も広がりも s 倍): 同じ重みで result_error が s 倍なら「属性の誤差は長さの単位を持つ」(重み 1 の偏差 1 ≈ 長さ L)。
// - 板は s = 1 のまま、使わない頂点を 1 つ遠く(板の 10 倍先)に置いて頂点配列の広がりだけ 10 倍にする: result_error が変わらなければ比例するのは
//   局所の辺長、10 倍なら頂点配列の広がり(Zen の cook はグループの簡約にメッシュ全体の頂点配列を渡す = 非 Sparse)。Sparse を付けた版も並べる
//   (Sparse は参照される頂点の広がりで正規化する = README)。
// - 尺度係数(BuildMeshlets.cpp の AttributeWeightScaleOf と同じ式 = clamp(平均辺長 / 0.05, 1e-3, 1e3)、平均辺長 = sqrt(2 × 三角形の平均面積))を
//   重みに掛けた実効の倍率も並べる(cook はこの値を meshopt に渡す)。
// 動かし方: Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=MeshletCookTest.DISABLED_MeshoptAttributeErrorUnit
TEST(MeshletCookTest, DISABLED_MeshoptAttributeErrorUnit)
{
	constexpr uint32_t kCells{ 8 };
	constexpr float kWeight{ 0.5f };
	constexpr float kReferenceEdge{ 0.05f }; // BuildMeshlets.cpp の kAttributeWeightReferenceEdge
	struct Plate final
	{
		std::vector<float> positions{};
		std::vector<float> colors{};
		std::vector<unsigned char> lock{};
		std::vector<uint32_t> indices{};
	};
	// scale = 板の一辺の倍率(セル = scale m)。farVertex > 0 なら使わない頂点を (farVertex, 0, farVertex) に 1 つ足す。
	const auto makePlate{ [&](const float scale, const float farVertex)
	{
		Plate p{};
		for (uint32_t z = 0; z <= kCells; ++z)
		{
			for (uint32_t x = 0; x <= kCells; ++x)
			{
				p.positions.insert(p.positions.end(), { static_cast<float>(x) * scale, 0.0f, static_cast<float>(z) * scale });
				const uint32_t i{ z * (kCells + 1) + x };
				const auto hash{ [i](const float k) { const float s{ std::sin(static_cast<float>(i) * k) * 43758.5453f }; return s - std::floor(s); } };
				p.colors.insert(p.colors.end(), { hash(12.9898f), hash(78.233f), hash(37.719f) });
				p.lock.push_back(x == 0 || x == kCells || z == 0 || z == kCells ? static_cast<unsigned char>(meshopt_SimplifyVertex_Lock) : static_cast<unsigned char>(0));
			}
		}
		if (farVertex > 0.0f)
		{
			p.positions.insert(p.positions.end(), { farVertex, 0.0f, farVertex });
			p.colors.insert(p.colors.end(), { 0.0f, 0.0f, 0.0f });
			p.lock.push_back(0);
		}
		for (uint32_t z = 0; z < kCells; ++z)
		{
			for (uint32_t x = 0; x < kCells; ++x)
			{
				const uint32_t i00{ z * (kCells + 1) + x }, i10{ i00 + 1 }, i01{ i00 + kCells + 1 }, i11{ i01 + 1 };
				p.indices.insert(p.indices.end(), { i00, i01, i10, i10, i01, i11 });
			}
		}
		return p;
	} };
	// 位置だけ = 重み 0 の属性つき(T1b の「重み 0」= lib の下限。外周の Lock は同じ)。
	const auto resultError{ [](const Plate& p, const float weight, const uint32_t flags)
	{
		const float weights[3]{ weight, weight, weight };
		std::vector<uint32_t> destination(p.indices.size(), 0u);
		float error{ -1.0f };
		const size_t count{ meshopt_simplifyWithAttributes(destination.data(), p.indices.data(), p.indices.size(), p.positions.data(),
			p.positions.size() / 3, 3 * sizeof(float), p.colors.data(), 3 * sizeof(float), weights, 3, p.lock.data(), p.indices.size() / 2, FLT_MAX,
			flags, &error) };
		return std::pair<float, size_t>{ error, count / 3 };
	} };
	// AttributeWeightScaleOf と同じ式(三角形の平均面積から平均辺長)。
	const auto scaleFactorOf{ [&](const Plate& p)
	{
		double area{ 0.0 };
		for (size_t i = 0; i + 2 < p.indices.size(); i += 3)
		{
			const float* const a{ &p.positions[p.indices[i] * 3] };
			const float* const b{ &p.positions[p.indices[i + 1] * 3] };
			const float* const c{ &p.positions[p.indices[i + 2] * 3] };
			const double ux{ static_cast<double>(b[0]) - a[0] }, uy{ static_cast<double>(b[1]) - a[1] }, uz{ static_cast<double>(b[2]) - a[2] };
			const double vx{ static_cast<double>(c[0]) - a[0] }, vy{ static_cast<double>(c[1]) - a[1] }, vz{ static_cast<double>(c[2]) - a[2] };
			const double nx{ uy * vz - uz * vy }, ny{ uz * vx - ux * vz }, nz{ ux * vy - uy * vx };
			area += 0.5 * std::sqrt(nx * nx + ny * ny + nz * nz);
		}
		const double meanEdge{ std::sqrt(2.0 * area / static_cast<double>(p.indices.size() / 3)) };
		return std::clamp(static_cast<float>(meanEdge / kReferenceEdge), 1.0e-3f, 1.0e3f);
	} };
	constexpr uint32_t kFlags{ meshopt_SimplifyErrorAbsolute | meshopt_SimplifyPermissive };
	struct Row final
	{
		const char* name;
		float scale;
		float farVertex;
		uint32_t flags;
	};
	const Row rows[]{
		{ "s=0.05(Venice の LOD0 の辺)", 0.05f, 0.0f, kFlags },
		{ "s=0.5", 0.5f, 0.0f, kFlags },
		{ "s=1(T1b と同じ)", 1.0f, 0.0f, kFlags },
		{ "s=10", 10.0f, 0.0f, kFlags },
		{ "s=1 + 遠い頂点 80 m(広がりだけ 10 倍)", 1.0f, 80.0f, kFlags },
		{ "s=1 + 遠い頂点 80 m + Sparse", 1.0f, 80.0f, kFlags | meshopt_SimplifySparse },
		{ "s=1 + Sparse", 1.0f, 0.0f, kFlags | meshopt_SimplifySparse },
	};
	const Plate reference{ makePlate(1.0f, 0.0f) };
	const float referenceError{ resultError(reference, kWeight, kFlags).first };
	const float referenceScaled{ resultError(reference, kWeight * scaleFactorOf(reference), kFlags).first };
	std::printf("[attr-unit] 重み %.2f、板 %u×%u セル。比 = s=1 の値に対する倍率\n", static_cast<double>(kWeight), kCells, kCells);
	std::printf("[attr-unit] %-44s | %10s | %12s %8s | %12s | %8s | %12s %8s | %s\n", "条件", "重み 0", "重み 0.5", "比",
		"÷ セル", "尺度係数", "×係数の重み", "比", "三角形(位置 / 重み / ×係数)");
	for (const Row& row : rows)
	{
		const Plate plate{ makePlate(row.scale, row.farVertex) };
		const auto positionOnly{ resultError(plate, 0.0f, row.flags) };
		const auto weighted{ resultError(plate, kWeight, row.flags) };
		const float factor{ scaleFactorOf(plate) };
		const auto scaled{ resultError(plate, kWeight * factor, row.flags) };
		std::printf("[attr-unit] %-44s | %10.4g | %12.6g %8.3f | %12.6g | %8.3g | %12.6g %8.3f | %zu / %zu / %zu\n", row.name,
			static_cast<double>(positionOnly.first), static_cast<double>(weighted.first), static_cast<double>(weighted.first / referenceError),
			static_cast<double>(weighted.first / row.scale), static_cast<double>(factor),
			static_cast<double>(scaled.first), static_cast<double>(scaled.first / referenceScaled),
			positionOnly.second, weighted.second, scaled.second);
	}
	// 重みに対する線形性(s = 1): 重みを 2 倍・10 倍にして result_error が何倍か(属性の誤差が支配なら重みに比例)。
	for (const float weight : { 0.25f, 0.5f, 1.0f, 5.0f, 16.0f })
	{
		std::printf("[attr-unit] s=1 重み %5.2f → result_error %.6g(重み 0.5 の %.3f 倍)\n", static_cast<double>(weight),
			static_cast<double>(resultError(reference, weight, kFlags).first),
			static_cast<double>(resultError(reference, weight, kFlags).first / referenceError));
	}
}

namespace
{
	// 位置の代表(同じ位置の最初の頂点 index)。DiscontinuityEdges の positionRemap の作り方そのもの(meshopt_generatePositionRemap と同じ意味)。
	[[nodiscard]] std::vector<uint32_t> PositionRemapOf(const RenderMeshData& mesh)
	{
		std::vector<uint32_t> remap(mesh.vertices.size());
		std::map<PositionKey, uint32_t> first{};
		for (uint32_t v = 0; v < static_cast<uint32_t>(mesh.vertices.size()); ++v)
		{
			remap[v] = first.try_emplace(PositionOf(mesh, v), v).first->second;
		}
		return remap;
	}

	[[nodiscard]] std::vector<std::array<uint32_t, 3>> AsTuples(const std::vector<MeshDiscontinuityEdge>& edges)
	{
		std::vector<std::array<uint32_t, 3>> out{};
		for (const MeshDiscontinuityEdge& e : edges)
		{
			out.push_back({ e.a, e.b, e.kinds });
		}
		return out;
	}
}

// 不連続の辺の判定(MeshletBoundaryPricing.md D2'、§5.2 T1c)を公開関数 DiscontinuityEdges で直接見る。T1 は色の島 1 つの統合テストなので、
// 種類の分離・flags の扱い・3 枚以上の共有・走査順に依らないことはここで小さな入力に手で決めた期待値で検査する。
// 四角形 P0..P3 を対角 P0–P2 で 2 三角形に分け、片方の三角形が P0(辺の小さい側)または P2(大きい側)の複製を使う。複製の属性の違いの
// 種類だけが不連続の種類ビットに出る。法線だけの違い(硬いエッジ)は不連続ではない。色 / UV1 は vertexAttributeFlags が立っているときだけ比べる
// (簡約が見る属性と同じ)。開いた縁(1 枚しか使わない辺)は対象外。
TEST(MeshletCookTest, DiscontinuityEdgesClassifyKinds)
{
	enum class Differ : uint8_t
	{
		None,
		Uv0,
		Normal,
		Color,
		Uv1,
		Uv0AndColor,
	};
	struct Case final
	{
		const char* name;
		Differ differ;
		bool duplicateHigh; // 複製する端点: false = P0(位置の代表 0 = 辺の小さい側)/ true = P2(代表 2 = 大きい側)
		uint32_t flags;
		uint32_t expectedKinds; // 0 = 不連続の辺なし
	};
	const Case cases[]{
		{ "uv0 / low", Differ::Uv0, false, kMeshVertexAttributeAll, kMeshDiscontinuityUv0 },
		{ "uv0 / high", Differ::Uv0, true, kMeshVertexAttributeAll, kMeshDiscontinuityUv0 },
		{ "normal only", Differ::Normal, false, kMeshVertexAttributeAll, 0u },
		{ "same attributes", Differ::None, false, kMeshVertexAttributeAll, 0u },
		{ "color / flag on", Differ::Color, false, kMeshVertexAttributeColor0, kMeshDiscontinuityColor },
		{ "color / flag off", Differ::Color, false, kMeshVertexAttributeUv1, 0u },
		{ "uv1 / flag on", Differ::Uv1, true, kMeshVertexAttributeUv1, kMeshDiscontinuityUv1 },
		{ "uv1 / flag off", Differ::Uv1, true, kMeshVertexAttributeColor0, 0u },
		{ "uv0 + color", Differ::Uv0AndColor, false, kMeshVertexAttributeAll, kMeshDiscontinuityUv0 | kMeshDiscontinuityColor },
	};
	const auto addVertex{ [](RenderMeshData& mesh, const float x, const float z)
	{
		StaticMeshVertex v{};
		v.position[0] = x;
		v.position[2] = z;
		v.normal[1] = 1.0f;
		v.uv[0] = x;
		v.uv[1] = z;
		mesh.vertices.push_back(v);
		mesh.vertexAttributes.push_back(StaticMeshVertexAttributes{ .uv1 = { x, z } });
		return static_cast<uint32_t>(mesh.vertices.size() - 1);
	} };
	// 四角形 + source の複製(位置は同じ。属性だけ differ に従って変える)。返り値 = 複製の index。
	const auto makeQuad{ [&](RenderMeshData& mesh, const Differ differ, const bool duplicateHigh)
	{
		const uint32_t p0{ addVertex(mesh, 0.0f, 0.0f) };
		const uint32_t p1{ addVertex(mesh, 1.0f, 0.0f) };
		const uint32_t p2{ addVertex(mesh, 1.0f, 1.0f) };
		const uint32_t p3{ addVertex(mesh, 0.0f, 1.0f) };
		const uint32_t source{ duplicateHigh ? p2 : p0 };
		mesh.vertices.push_back(mesh.vertices[source]);
		mesh.vertexAttributes.push_back(mesh.vertexAttributes[source]);
		const uint32_t dup{ static_cast<uint32_t>(mesh.vertices.size() - 1) };
		switch (differ)
		{
		case Differ::None:
			break;
		case Differ::Uv0:
			mesh.vertices[dup].uv[0] += 0.5f;
			break;
		case Differ::Normal:
			mesh.vertices[dup].normal[0] = 0.6f;
			mesh.vertices[dup].normal[1] = 0.8f;
			break;
		case Differ::Color:
			mesh.vertexAttributes[dup].color0[0] = 0;
			break;
		case Differ::Uv1:
			mesh.vertexAttributes[dup].uv1[0] += 0.5f;
			break;
		case Differ::Uv0AndColor:
			mesh.vertices[dup].uv[0] += 0.5f;
			mesh.vertexAttributes[dup].color0[0] = 0;
			break;
		}
		// T0 = (P0, P1, P2)、T1 = (P0, P2, P3)。T1 は複製側の端点を dup で参照する = 対角 P0–P2 の wedge が T0 と違う。
		mesh.indices = { p0, p1, p2, duplicateHigh ? p0 : dup, duplicateHigh ? dup : p2, p3 };
		return dup;
	} };
	for (const Case& c : cases)
	{
		SCOPED_TRACE(c.name);
		RenderMeshData mesh{};
		(void)makeQuad(mesh, c.differ, c.duplicateHigh);
		mesh.vertexAttributeFlags = c.flags;
		const std::vector<MeshDiscontinuityEdge> edges{ DiscontinuityEdges(mesh, mesh.indices, PositionRemapOf(mesh)) };
		if (c.expectedKinds == 0)
		{
			EXPECT_TRUE(edges.empty()) << "不連続でない辺が数えられた(辺 " << edges.size() << ")";
			continue;
		}
		ASSERT_EQ(edges.size(), 1u) << "対角 P0–P2 だけが不連続の辺(開いた縁は対象外)";
		EXPECT_EQ(edges[0].a, 0u);
		EXPECT_EQ(edges[0].b, 2u);
		EXPECT_EQ(edges[0].kinds, c.expectedKinds);
	}
	// 3 枚以上の共有: T0 = (P0, P1, P2)、T1 = (P0, P2, P3)(T0 と同じ wedge)、T2 = (dup, P2, P4)(P4 = 上の頂点。dup = P0 の UV0 違いの複製)。
	// どれか 2 枚が違えば不連続(T0 と T1 だけなら同じ wedge = 不連続でない)。三角形の順と頂点の回転を変えても結果(昇順の辺の列)は同じ。
	{
		RenderMeshData mesh{};
		const uint32_t dup{ makeQuad(mesh, Differ::Uv0, /*duplicateHigh*/ false) };
		mesh.vertexAttributeFlags = kMeshVertexAttributeAll;
		const uint32_t p4{ addVertex(mesh, 0.5f, 0.5f) };
		mesh.vertices[p4].position[1] = 1.0f;
		const std::vector<uint32_t> remap{ PositionRemapOf(mesh) };
		const std::vector<uint32_t> twoSame{ 0u, 1u, 2u, 0u, 2u, 3u };
		EXPECT_TRUE(DiscontinuityEdges(mesh, twoSame, remap).empty()) << "同じ wedge を使う 2 枚の共有辺が不連続と数えられた";
		const std::vector<uint32_t> three{ 0u, 1u, 2u, 0u, 2u, 3u, dup, 2u, p4 };
		const std::vector<std::array<uint32_t, 3>> expected{ { 0u, 2u, kMeshDiscontinuityUv0 } };
		EXPECT_EQ(AsTuples(DiscontinuityEdges(mesh, three, remap)), expected) << "3 枚が共有する辺で 1 枚だけ wedge が違う = 不連続";
		const std::vector<uint32_t> shuffled{ p4, dup, 2u, 2u, 3u, 0u, 1u, 2u, 0u };
		EXPECT_EQ(AsTuples(DiscontinuityEdges(mesh, shuffled, remap)), expected) << "三角形の順・頂点の回転で結果が変わる(走査順に依っている)";
	}
}

// 不連続線のずれの規則(MeshletBoundaryPricing.md D2'、§5.2 T1d)を公開関数 DiscontinuityDeviation で直接見る。辺の列は手で与え(頂点は位置だけ)、
// 期待値は手計算。別の規則(半径で頭打ち・消えた線を距離で測る・跳びを半径で測る・種類を混ぜる・対応しない成分まで相手にする)では別の値になる
// ように入力を選ぶ。走査順に依らない(辺の列を逆順にしても同じ値)。
TEST(MeshletCookTest, DiscontinuityDeviationFollowsCorrespondenceRules)
{
	RenderMeshData mesh{};
	const auto vertex{ [&](const float x, const float z)
	{
		StaticMeshVertex v{};
		v.position[0] = x;
		v.position[2] = z;
		v.normal[1] = 1.0f;
		mesh.vertices.push_back(v);
		return static_cast<uint32_t>(mesh.vertices.size() - 1);
	} };
	const auto edge{ [](const uint32_t a, const uint32_t b, const uint32_t kinds)
	{
		return MeshDiscontinuityEdge{ .a = a, .b = b, .kinds = kinds };
	} };
	const auto reversed{ [](std::vector<MeshDiscontinuityEdge> edges)
	{
		std::reverse(edges.begin(), edges.end());
		return edges;
	} };
	using Edges = std::vector<MeshDiscontinuityEdge>;
	constexpr uint32_t kUv0{ kMeshDiscontinuityUv0 };
	constexpr uint32_t kColor{ kMeshDiscontinuityColor };
	// 位置(全部一意 = 位置の代表は頂点 index そのもの)。
	const uint32_t a0{ vertex(0.0f, 0.0f) };  // 0
	const uint32_t a1{ vertex(2.0f, 0.0f) };  // 1: 線 A = a0–a1(長さ 2、半径 1)
	const uint32_t c0{ vertex(0.0f, 10.0f) }; // 2
	const uint32_t c1{ vertex(2.0f, 10.0f) }; // 3
	const uint32_t c2{ vertex(4.0f, 10.0f) }; // 4: 線 C = c0–c1–c2(A から z 方向に 10 離れる)
	const uint32_t m1{ vertex(1.0f, 1.0f) };  // 5: a0–m1 = A を a0 を軸に z 方向へ回した線
	const uint32_t l1{ vertex(4.0f, 0.0f) };  // 6: 線 L = a0–l1(長さ 4、半径 2)
	const uint32_t r1{ vertex(0.0f, 1.0f) };  // 7: a0–r1 = L を a0 を軸に 90° 回した短い線
	const uint32_t j0{ vertex(3.5f, 0.1f) };  // 8
	const uint32_t j1{ vertex(4.5f, 0.1f) };  // 9: 線 J = j0–j1(L の端の近く。端点は共有しない)
	// 両方空 = 0。
	EXPECT_EQ(DiscontinuityDeviation(mesh, Edges{}, Edges{}), 0.0f);
	// (1) 動いた線は頭打ちなし: 短い線 A' = a0–a1'(a1' = (1,0,0)。半径 0.5)→ a0–m1(a0 を共有 = 対応。m1 = (1,0,1))。
	//     A' の標本 → 相手: a1' から線分 (0,0,0)–(1,0,1) まで √0.5 ≈ 0.71。相手の標本 → A': m1 から x 軸まで 1.0。期待 = 1.0(> 両成分の半径 0.5 / 0.71 =
	//     半径で頭打ちにすると 0.71 になる)。
	{
		const uint32_t a1s{ vertex(1.0f, 0.0f) };
		const Edges in{ edge(a0, a1s, kUv0) };
		const Edges out{ edge(a0, m1, kUv0) };
		const float d{ DiscontinuityDeviation(mesh, in, out) };
		EXPECT_NEAR(d, 1.0f, 1.0e-5f) << "対応のある線のずれが頭打ちされている(半径 0.5)か、距離の取り方が違う";
		EXPECT_EQ(DiscontinuityDeviation(mesh, reversed(in), reversed(out)), d);
	}
	// (2) 消えた線 = その成分の半径(他の出力の線までの距離ではない): A が消え、C は不変。期待 = A の半径 1.0(距離で測ると 10)。
	{
		const Edges in{ edge(a0, a1, kUv0), edge(c0, c1, kUv0), edge(c1, c2, kUv0) };
		const Edges out{ edge(c0, c1, kUv0), edge(c1, c2, kUv0) };
		const float d{ DiscontinuityDeviation(mesh, in, out) };
		EXPECT_NEAR(d, 1.0f, 1.0e-5f) << "消えた線の誤差が成分の半径ではない";
		EXPECT_EQ(DiscontinuityDeviation(mesh, reversed(in), reversed(out)), d);
	}
	// (3) 跳び(対応の無い出力の線)= 入力の同種の全ての辺までの距離: C は不変、A が新しく現れる。期待 = 10(半径で測ると 1.0)。
	{
		const Edges in{ edge(c0, c1, kUv0), edge(c1, c2, kUv0) };
		const Edges out{ edge(c0, c1, kUv0), edge(c1, c2, kUv0), edge(a0, a1, kUv0) };
		const float d{ DiscontinuityDeviation(mesh, in, out) };
		EXPECT_NEAR(d, 10.0f, 1.0e-4f) << "跳びの誤差が入力の線までの距離ではない";
		EXPECT_EQ(DiscontinuityDeviation(mesh, reversed(in), reversed(out)), d);
	}
	// (4) 種類は別々: uv0 の線 A と色の線 C(c0–c1)が入力、出力は uv0 の線が c0–c1 の位置に(色の線は消えた)。
	//     uv0: A は消えた(半径 1.0)・出力は跳び(A までの距離 10)。色: 消えた(半径 1.0)。期待 = 10。種類を混ぜると c0–c1 が対応して 1.0 になる。
	{
		const Edges in{ edge(a0, a1, kUv0), edge(c0, c1, kColor) };
		const Edges out{ edge(c0, c1, kUv0) };
		const float d{ DiscontinuityDeviation(mesh, in, out) };
		EXPECT_NEAR(d, 10.0f, 1.0e-4f) << "種類ごとに測っていない(uv0 の跳びが色の線との対応で消えた)";
		EXPECT_EQ(DiscontinuityDeviation(mesh, reversed(in), reversed(out)), d);
	}
	// (5) 対応のある線は対応する成分だけを相手に測る: 入力 L = a0–l1(x 軸、長さ 4)、出力 = a0–r1(a0 を共有 = 対応。90° 回った短い線)+ J(対応なし = 跳び)。
	//     L → a0–r1: l1 = (4,0,0) から (0,0,0)–(0,0,1) まで 4.0。a0–r1 → L: r1 から 1.0。J → L: j1 = (4.5,0,0.1) から √(0.25 + 0.01) ≈ 0.51。期待 = 4.0。
	//     出力の全ての辺を相手にすると l1 → J が 0.1 になり、L の中点 (2,0,0) → J の √(2.25 + 0.01) ≈ 1.50 が最大 = 4.0 にならない。
	{
		const Edges in{ edge(a0, l1, kUv0) };
		const Edges out{ edge(a0, r1, kUv0), edge(j0, j1, kUv0) };
		const float d{ DiscontinuityDeviation(mesh, in, out) };
		EXPECT_NEAR(d, 4.0f, 1.0e-4f) << "対応のある線のずれを、対応しない出力の線まで相手にして測っている";
		EXPECT_EQ(DiscontinuityDeviation(mesh, reversed(in), reversed(out)), d);
	}
	// (6) 片側だけ: 入力だけ(全部消えた)= 半径、出力だけ(入力に同種の辺が無い)= 半径。L の半径 2.0。
	{
		const Edges only{ edge(a0, l1, kUv0) };
		EXPECT_NEAR(DiscontinuityDeviation(mesh, only, Edges{}), 2.0f, 1.0e-5f) << "全部消えた線の誤差が半径ではない";
		EXPECT_NEAR(DiscontinuityDeviation(mesh, Edges{}, only), 2.0f, 1.0e-5f) << "入力に無い種類の新しい線の誤差が半径ではない";
	}
}

namespace
{
	// 格子に乗らない座標の起伏つきグリッド(境界は頂点から正しく作る)。cellSize と origin を振って、
	// 量子化の格子(既定 step = 2^-11 m)に対する三角形の大きさ・格子 index の大きさを変える。
	RenderMeshData MakeOffLatticeGridMesh(const uint32_t cells, const float cellSize, const float amplitude, const float origin[3])
	{
		RenderMeshData mesh{};
		uint32_t state{ 0x9E3779B9u };
		const auto noise{ [&]()
		{
			state = state * 1664525u + 1013904223u;
			return static_cast<float>(state >> 8) / 16777216.0f - 0.5f; // [-0.5, 0.5)
		} };
		float lo[3]{ FLT_MAX, FLT_MAX, FLT_MAX };
		float hi[3]{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
		for (uint32_t z = 0; z <= cells; ++z)
		{
			for (uint32_t x = 0; x <= cells; ++x)
			{
				StaticMeshVertex v{};
				v.position[0] = origin[0] + (static_cast<float>(x) + 0.37f * noise()) * cellSize;
				v.position[1] = origin[1] + amplitude * (std::sin(static_cast<float>(x) * 0.45f) * std::cos(static_cast<float>(z) * 0.4f) + 0.3f * noise());
				v.position[2] = origin[2] + (static_cast<float>(z) + 0.37f * noise()) * cellSize;
				v.normal[1] = 1.0f;
				v.uv[0] = static_cast<float>(x) / static_cast<float>(cells);
				v.uv[1] = static_cast<float>(z) / static_cast<float>(cells);
				for (uint32_t axis = 0; axis < 3; ++axis)
				{
					lo[axis] = (std::min)(lo[axis], v.position[axis]);
					hi[axis] = (std::max)(hi[axis], v.position[axis]);
				}
				mesh.vertices.push_back(v);
			}
		}
		for (uint32_t z = 0; z < cells; ++z)
		{
			for (uint32_t x = 0; x < cells; ++x)
			{
				const uint32_t i00{ z * (cells + 1) + x }, i10{ i00 + 1 };
				const uint32_t i01{ i00 + cells + 1 }, i11{ i01 + 1 };
				mesh.indices.insert(mesh.indices.end(), { i00, i01, i10, i10, i01, i11 });
			}
		}
		mesh.subMeshes.push_back(StaticMeshSubMesh{
			.firstIndex = 0, .indexCount = static_cast<uint32_t>(mesh.indices.size()), .materialSlot = 0 });
		mesh.boundsMin = Vector3f{ lo[0], lo[1], lo[2] };
		mesh.boundsMax = Vector3f{ hi[0], hi[1], hi[2] };
		return mesh;
	}

	void ExpectBoundsCoverDrawnGeometry(const RenderMeshData& mesh, const char* const label)
	{
		const zen::test::MeshletBoundsAudit audit{ zen::test::AuditMeshletBounds(mesh) };
		std::printf("[quantbounds] %-14s clusters=%zu cone有効=%u 最大ずれ=%.3gmm slack=%.3gmm\n", label, mesh.meshlets.size(),
			audit.coneActiveClusters, audit.maxDrawnDeviation * 1000.0, static_cast<double>(audit.quantizationSlack) * 1000.0);
		EXPECT_EQ(audit.verticesOutsideSphere, 0u) << label << ": 描く頂点がクラスタ球の外(最大 " << audit.maxSphereExcess << " m)";
		EXPECT_EQ(audit.coneCulledFrontFacing, 0u) << label << ": コーン判定が表向きの三角形を持つクラスタを捨てる";
		EXPECT_EQ(audit.lodSpheresNotNested, 0u) << label << ": 親の LOD 球が子の LOD 球を含まない";
		EXPECT_EQ(audit.lodSharedValueMismatch, 0u) << label << ": グループ内で LOD 球の値が一致しない";
		EXPECT_EQ(audit.verticesOutsideInstanceSphere, 0u) << label << ": 描く頂点がインスタンス球の外";
		EXPECT_LE(audit.maxDrawnDeviation, static_cast<double>(audit.quantizationSlack)) << label << ": 量子化ずれが上界を超えた";
	}
}

// 境界は GPU が描く形(量子化 → 復号した頂点)を覆う(Docs/Design/MeshletRevision.md A1)。球は余白なしで検査する
// (実行時の視錐台・Hi-Z の判定に余白が無い)。fp32 の頂点から境界を作ると、球面上の頂点が丸めで外へ出て落ちる。
// QEM 簡約(QuadricSimplify)は縮約した頂点を新しい位置へ置き、mesh.vertices の末尾へ足す。平らな格子なら最適配置は面の上に
// 留まり(面から外れる解は二次誤差が大きい)、位置は元の AABB の内側。固定した頂点(サブメッシュ境界)は元のまま = 既存の外周一致テスト。
// 面の外へ置く・AABB の外へ置く・頂点を足さない(= meshoptimizer の挙動のまま)のどれでも落ちる。
TEST(MeshletCookTest, QuadricSimplifyAppendsVerticesOnTheSurface)
{
	RenderMeshData mesh{ MakeGridMesh(48, 48, 0.0f) };
	const size_t originalVertexCount{ mesh.vertices.size() };
	BuildMeshlets(mesh, MeshletBuildOptions{ .quadricSimplify = true });
	ASSERT_FALSE(mesh.dagGroups.empty());
	EXPECT_GT(mesh.vertices.size(), originalVertexCount) << "簡約が動かした頂点を末尾へ足していない";
	for (size_t v = originalVertexCount; v < mesh.vertices.size(); ++v)
	{
		const StaticMeshVertex& vertex{ mesh.vertices[v] };
		EXPECT_NEAR(vertex.position[1], 0.0f, 1.0e-4f) << "頂点 " << v << " が平らな面から外れた";
		EXPECT_GE(vertex.position[0], -1.0e-4f);
		EXPECT_LE(vertex.position[0], 48.0f + 1.0e-4f);
		EXPECT_GE(vertex.position[2], -1.0e-4f);
		EXPECT_LE(vertex.position[2], 48.0f + 1.0e-4f);
		const float normalLength{ std::sqrt(vertex.normal[0] * vertex.normal[0] + vertex.normal[1] * vertex.normal[1]
			+ vertex.normal[2] * vertex.normal[2]) };
		EXPECT_NEAR(normalLength, 1.0f, 1.0e-3f) << "頂点 " << v << " の法線が正規化されていない";
		EXPECT_TRUE(std::isfinite(vertex.uv[0]) && std::isfinite(vertex.uv[1]));
	}
	// 粗い段の頂点も AABB(量子化の入力)の内側 = 描く位置が元の位置からずれない(BoundsContainDecodedTriangles と同じ条件)。
	EXPECT_EQ(CountDagGroupsWithBoundaryMismatch(mesh), 0u);
}

// ---- 頂点を動かす簡約(MeshletBuildOptions::vertexUpdateFromLevel = meshopt_simplifyWithUpdate。MeshletCookQuality.md §16)----
namespace
{
	// 起伏つきグリッド(MakeGridMesh と同じ形・2 サブメッシュ)に、高さの式から求めた法線・接線(w は奥半分を −1)と、
	// withAttributes なら頂点カラー(位置のグラデーション)と UV1 を付ける。
	RenderMeshData MakeShadedGridMesh(const uint32_t cells, const float amplitude, const bool withAttributes)
	{
		RenderMeshData mesh{ MakeGridMesh(cells, cells, amplitude) };
		for (uint32_t z = 0; z <= cells; ++z)
		{
			for (uint32_t x = 0; x <= cells; ++x)
			{
				StaticMeshVertex& v{ mesh.vertices[z * (cells + 1) + x] };
				const float fx{ static_cast<float>(x) }, fz{ static_cast<float>(z) };
				const float dhdx{ 0.5f * amplitude * std::cos(fx * 0.5f) * std::cos(fz * 0.5f) };
				const float dhdz{ -0.5f * amplitude * std::sin(fx * 0.5f) * std::sin(fz * 0.5f) };
				const float nl{ std::sqrt(dhdx * dhdx + 1.0f + dhdz * dhdz) };
				v.normal[0] = -dhdx / nl;
				v.normal[1] = 1.0f / nl;
				v.normal[2] = -dhdz / nl;
				const float dot{ v.normal[0] };
				const float tx{ 1.0f - dot * v.normal[0] }, ty{ -dot * v.normal[1] }, tz{ -dot * v.normal[2] };
				const float tl{ std::sqrt(tx * tx + ty * ty + tz * tz) };
				v.tangent[0] = tx / tl;
				v.tangent[1] = ty / tl;
				v.tangent[2] = tz / tl;
				v.tangent[3] = z < cells / 2 ? 1.0f : -1.0f;
			}
		}
		if (withAttributes)
		{
			mesh.vertexAttributeFlags = kMeshVertexAttributeColor0 | kMeshVertexAttributeUv1;
			mesh.vertexAttributes.resize(mesh.vertices.size());
			for (size_t i = 0; i < mesh.vertices.size(); ++i)
			{
				const StaticMeshVertex& v{ mesh.vertices[i] };
				StaticMeshVertexAttributes& a{ mesh.vertexAttributes[i] };
				a.color0[0] = static_cast<uint8_t>(std::lround(255.0f * v.position[0] / static_cast<float>(cells)));
				a.color0[1] = static_cast<uint8_t>(std::lround(255.0f * v.position[2] / static_cast<float>(cells)));
				a.color0[2] = 128;
				a.color0[3] = 255;
				a.uv1[0] = 2.0f * v.uv[0];
				a.uv1[1] = 2.0f * v.uv[1];
			}
		}
		return mesh;
	}

	// MakeShadedGridMesh に UV の継ぎ目を 1 本足す: 列 x = cells / 2 の頂点を複製し(UV0 の u を +1)、その列より右のセルはその複製を参照する
	// (同じ位置に 2 つの頂点 = 継ぎ目。簡約が継ぎ目の片側だけ動かすと、グループの内側に位置の割れ目ができて外周が食い違う)。
	RenderMeshData MakeSeamGridMesh(const uint32_t cells, const float amplitude)
	{
		RenderMeshData mesh{ MakeShadedGridMesh(cells, amplitude, false) };
		const uint32_t mid{ cells / 2 };
		std::vector<uint32_t> duplicateOf(mesh.vertices.size(), UINT32_MAX);
		for (uint32_t z = 0; z <= cells; ++z)
		{
			const uint32_t original{ z * (cells + 1) + mid };
			StaticMeshVertex copy{ mesh.vertices[original] };
			copy.uv[0] += 1.0f;
			duplicateOf[original] = static_cast<uint32_t>(mesh.vertices.size());
			mesh.vertices.push_back(copy);
		}
		for (size_t t = 0; t + 2 < mesh.indices.size(); t += 3)
		{
			// 三角形の重心が継ぎ目の列より右なら、継ぎ目の列の頂点を複製へ差し替える。
			float cx{ 0.0f };
			for (size_t c = 0; c < 3; ++c)
			{
				cx += mesh.vertices[mesh.indices[t + c]].position[0];
			}
			if (cx / 3.0f <= static_cast<float>(mid))
			{
				continue;
			}
			for (size_t c = 0; c < 3; ++c)
			{
				const uint32_t v{ mesh.indices[t + c] };
				if (v < duplicateOf.size() && duplicateOf[v] != UINT32_MAX)
				{
					mesh.indices[t + c] = duplicateOf[v];
				}
			}
		}
		return mesh;
	}

	// グリッドの外周(メッシュの開いた縁)の頂点の固定(pinnedVertexLock)。頂点を動かす簡約は開いた縁の頂点も縁に沿って動かす
	// (隣が無いのでひび割れではないが、位置が LOD0 の縁から外れるので CountDagGroupsWithBoundaryMismatch の「開いた縁は比べない」が
	// 見分けられない)。外周を固定すると、残る食い違いはグループ境界・サブメッシュ境界のひび割れだけになる。
	[[nodiscard]] std::vector<unsigned char> OuterRingLock(const RenderMeshData& mesh, const uint32_t cells)
	{
		std::vector<unsigned char> lock(mesh.vertices.size(), 0);
		const float edge{ static_cast<float>(cells) };
		for (size_t v = 0; v < mesh.vertices.size(); ++v)
		{
			const float* const p{ mesh.vertices[v].position };
			if (p[0] == 0.0f || p[0] == edge || p[2] == 0.0f || p[2] == edge)
			{
				lock[v] = meshopt_SimplifyVertex_Lock;
			}
		}
		return lock;
	}

	[[nodiscard]] MeshletBuildOptions VertexUpdateOptions(const uint32_t fromLevel)
	{
		MeshletBuildOptions options{};
		options.vertexUpdateFromLevel = fromLevel;
		return options;
	}

	// cook の出力(頂点・追加属性・クラスタ・DAG)がバイト一致するか。
	void ExpectSameCookOutput(const RenderMeshData& a, const RenderMeshData& b, const char* const label)
	{
		ASSERT_EQ(a.vertices.size(), b.vertices.size()) << label;
		EXPECT_EQ(0, std::memcmp(a.vertices.data(), b.vertices.data(), a.vertices.size() * sizeof(StaticMeshVertex))) << label << ": 頂点";
		ASSERT_EQ(a.vertexAttributes.size(), b.vertexAttributes.size()) << label;
		EXPECT_EQ(0, std::memcmp(a.vertexAttributes.data(), b.vertexAttributes.data(), a.vertexAttributes.size() * sizeof(StaticMeshVertexAttributes)))
			<< label << ": 追加属性";
		ASSERT_EQ(a.meshlets.size(), b.meshlets.size()) << label;
		EXPECT_EQ(0, std::memcmp(a.meshlets.data(), b.meshlets.data(), a.meshlets.size() * sizeof(StaticMeshMeshlet))) << label << ": クラスタ";
		ASSERT_EQ(a.meshletCullInfo.size(), b.meshletCullInfo.size()) << label;
		EXPECT_EQ(0, std::memcmp(a.meshletCullInfo.data(), b.meshletCullInfo.data(), a.meshletCullInfo.size() * sizeof(MeshletCullInfo)))
			<< label << ": LOD 球と誤差";
		EXPECT_EQ(a.meshletVertices, b.meshletVertices) << label;
		EXPECT_EQ(a.meshletTriangles, b.meshletTriangles) << label;
		EXPECT_EQ(a.meshletHierarchy, b.meshletHierarchy) << label;
	}
}

// 頂点を動かす簡約は、グループ境界・サブメッシュ境界(固定)を動かさない = DAG の各グループで子と親の外周が位置で一致する(ひび割れなし)。
// 元の頂点(LOD0 と前の段が参照する)は書き換えず、動いた頂点だけを末尾へ足し、足した頂点はどれもクラスタが参照する(使わない分は詰める)。
// 誤差は単調(親 ≥ 子)、境界は描く形を覆う。診断の頂点の増分は実際の増分と一致する。UV の継ぎ目(同じ位置の 2 頂点)は両側が同じ位置へ動く
// (片側だけ動くとグループの内側に割れ目ができ、親の外周に余計な辺が出て食い違う)。
// 固定を簡約へ渡さない・元の頂点をその場で書き換える・詰めないのどれでも落ちる。
TEST(MeshletCookTest, VertexUpdateKeepsDagWatertightAndAppendsOnlyUsedVertices)
{
	for (const uint32_t variant : { 0u, 1u, 2u })
	{
		const bool withAttributes{ variant == 1 };
		const RenderMeshData source{ variant == 2 ? MakeSeamGridMesh(64, 1.5f) : MakeShadedGridMesh(64, 1.5f, withAttributes) };
		RenderMeshData mesh{ source };
		MeshletBuildDiagnostics diagnostics{};
		MeshletBuildOptions options{ VertexUpdateOptions(1) };
		options.diagnostics = &diagnostics;
		const std::vector<unsigned char> ring{ OuterRingLock(source, 64) };
		options.pinnedVertexLock = ring;
		BuildMeshlets(mesh, options);
		const char* const label{ variant == 0 ? "追加属性なし" : variant == 1 ? "色 + UV1 あり" : "UV の継ぎ目あり" };
		ASSERT_FALSE(mesh.dagGroups.empty()) << label;
		ASSERT_GT(mesh.vertices.size(), source.vertices.size()) << label << ": 頂点を動かす簡約が頂点を足していない";
		EXPECT_EQ(0, std::memcmp(mesh.vertices.data(), source.vertices.data(), source.vertices.size() * sizeof(StaticMeshVertex)))
			<< label << ": 元の頂点が書き換わった(前の段のクラスタの形が変わる)";
		EXPECT_EQ(mesh.indices, source.indices) << label;
		EXPECT_EQ(mesh.vertexAttributes.size(), withAttributes ? mesh.vertices.size() : 0u) << label;
		EXPECT_EQ(CountDagGroupsWithBoundaryMismatch(mesh), 0u) << label << ": グループの外周が変わった(ひび割れ)";

		std::vector<unsigned char> referenced(mesh.vertices.size(), 0);
		for (const uint32_t v : mesh.meshletVertices)
		{
			ASSERT_LT(v, mesh.vertices.size());
			referenced[v] = 1;
		}
		for (size_t v = source.vertices.size(); v < mesh.vertices.size(); ++v)
		{
			EXPECT_EQ(referenced[v], 1u) << label << ": 足した頂点 " << v << " をどのクラスタも参照しない(詰めていない)";
		}
		for (const MeshletCullInfo& info : mesh.meshletCullInfo)
		{
			if (info.parentError < FLT_MAX)
			{
				EXPECT_GE(info.parentError, info.lodError) << label << ": 誤差が単調でない";
			}
		}
		ExpectBoundsCoverDrawnGeometry(mesh, label);

		uint64_t groupsUpdated{ 0 }, appended{ 0 };
		for (const MeshletBuildLevelDiagnostics& level : diagnostics.levels)
		{
			groupsUpdated += level.groupsVertexUpdated;
			appended += level.vertexUpdateAppendedVertices;
		}
		EXPECT_GT(groupsUpdated, 0u) << label;
		EXPECT_EQ(diagnostics.vertexUpdateKeptVertices, mesh.vertices.size() - source.vertices.size()) << label;
		EXPECT_GE(appended, diagnostics.vertexUpdateKeptVertices) << label;
		EXPECT_EQ(diagnostics.levels.empty() ? 0u : diagnostics.levels[0].groupsVertexUpdated, 0u) << label << ": LOD0 は簡約しない";
	}
}

// テスト専用の固定(pinnedVertexLock)も簡約へ引き継ぐ: 固定した頂点は、それを含むグループの親の段にも同じ位置で残る(動かない・潰れない)。
// 固定を局所配列へ写さないと、固定した列が潰れて落ちる。
TEST(MeshletCookTest, VertexUpdateKeepsPinnedVertices)
{
	const uint32_t cells{ 64 };
	RenderMeshData mesh{ MakeShadedGridMesh(cells, 1.5f, false) };
	std::vector<unsigned char> pinned{ OuterRingLock(mesh, cells) };
	std::set<PositionKey> pinnedPositions{};
	for (uint32_t z = 0; z <= cells; ++z)
	{
		for (const uint32_t x : { 21u, 43u })
		{
			const uint32_t v{ z * (cells + 1) + x };
			pinned[v] = meshopt_SimplifyVertex_Lock;
			pinnedPositions.insert(PositionOf(mesh, v));
		}
	}
	MeshletBuildOptions options{ VertexUpdateOptions(1) };
	options.pinnedVertexLock = pinned;
	BuildMeshlets(mesh, options);
	ASSERT_FALSE(mesh.dagGroups.empty());
	uint32_t checkedGroups{ 0 };
	for (const MeshletDagGroup& group : mesh.dagGroups)
	{
		std::set<PositionKey> memberPinned{};
		for (const std::array<PositionKey, 3>& t : PositionTrianglesOf(mesh, group.members))
		{
			for (const PositionKey& p : t)
			{
				if (pinnedPositions.contains(p))
				{
					memberPinned.insert(p);
				}
			}
		}
		std::set<PositionKey> generatedPositions{};
		for (const std::array<PositionKey, 3>& t : PositionTrianglesOf(mesh, group.generated))
		{
			generatedPositions.insert(t.begin(), t.end());
		}
		for (const PositionKey& p : memberPinned)
		{
			EXPECT_TRUE(generatedPositions.contains(p)) << "固定した頂点 (" << p[0] << ", " << p[1] << ", " << p[2] << ") が親の段で消えた / 動いた";
		}
		checkedGroups += memberPinned.empty() ? 0u : 1u;
	}
	EXPECT_GT(checkedGroups, 0u);
	EXPECT_EQ(CountDagGroupsWithBoundaryMismatch(mesh), 0u);
}

// 足した頂点の属性: 法線は単位長、接線は法線に直交する単位ベクトルで w(MikkTSpace の符号)は元のまま ±1、UV / UV1 は有限、
// 追加属性は頂点と同じ長さ。簡約が返した値は実際に使う(足した頂点の中に、元のどの頂点とも違う法線と、元のどの頂点とも違う位置を持つものがある)。
// 接線が法線と平行な入力(射影が退化)でも、足した頂点の接線は法線に直交する(古い接線を残さない)。
// 法線を正規化しない・接線を直交化しない・退化を放置する・w を書き換える・返った位置を捨てるのどれでも落ちる。
TEST(MeshletCookTest, VertexUpdateNormalizesAppendedAttributes)
{
	for (const bool degenerateTangents : { false, true })
	{
		RenderMeshData source{ MakeShadedGridMesh(64, 1.5f, true) };
		if (degenerateTangents)
		{
			for (StaticMeshVertex& v : source.vertices)
			{
				v.tangent[0] = v.normal[0];
				v.tangent[1] = v.normal[1];
				v.tangent[2] = v.normal[2];
			}
		}
		const char* const label{ degenerateTangents ? "接線 = 法線" : "通常の接線" };
		RenderMeshData mesh{ source };
		BuildMeshlets(mesh, VertexUpdateOptions(1));
		ASSERT_GT(mesh.vertices.size(), source.vertices.size()) << label;
		ASSERT_EQ(mesh.vertexAttributes.size(), mesh.vertices.size()) << label;
		std::set<std::array<float, 3>> sourceNormals{};
		std::set<PositionKey> sourcePositions{};
		for (size_t i = 0; i < source.vertices.size(); ++i)
		{
			const StaticMeshVertex& v{ source.vertices[i] };
			sourceNormals.insert({ v.normal[0], v.normal[1], v.normal[2] });
			sourcePositions.insert(PositionOf(source, static_cast<uint32_t>(i)));
		}
		uint32_t newNormals{ 0 };
		uint32_t newPositions{ 0 };
		for (size_t i = source.vertices.size(); i < mesh.vertices.size(); ++i)
		{
			const StaticMeshVertex& v{ mesh.vertices[i] };
			const float nl{ std::sqrt(v.normal[0] * v.normal[0] + v.normal[1] * v.normal[1] + v.normal[2] * v.normal[2]) };
			EXPECT_NEAR(nl, 1.0f, 1.0e-4f) << label << ": 頂点 " << i << " の法線が正規化されていない";
			const float tl{ std::sqrt(v.tangent[0] * v.tangent[0] + v.tangent[1] * v.tangent[1] + v.tangent[2] * v.tangent[2]) };
			EXPECT_NEAR(tl, 1.0f, 1.0e-4f) << label << ": 頂点 " << i << " の接線が単位長でない";
			const float dot{ v.tangent[0] * v.normal[0] + v.tangent[1] * v.normal[1] + v.tangent[2] * v.normal[2] };
			EXPECT_NEAR(dot, 0.0f, 1.0e-4f) << label << ": 頂点 " << i << " の接線が法線に直交していない";
			EXPECT_TRUE(v.tangent[3] == 1.0f || v.tangent[3] == -1.0f) << label << ": 頂点 " << i << " の接線の w = " << v.tangent[3];
			EXPECT_TRUE(std::isfinite(v.uv[0]) && std::isfinite(v.uv[1]));
			const StaticMeshVertexAttributes& a{ mesh.vertexAttributes[i] };
			EXPECT_TRUE(std::isfinite(a.uv1[0]) && std::isfinite(a.uv1[1]));
			newNormals += sourceNormals.contains({ v.normal[0], v.normal[1], v.normal[2] }) ? 0u : 1u;
			newPositions += sourcePositions.contains(PositionOf(mesh, static_cast<uint32_t>(i))) ? 0u : 1u;
		}
		EXPECT_GT(newNormals, 0u) << label << ": 簡約が返した法線を使っていない";
		EXPECT_GT(newPositions, 0u) << label << ": 簡約が返した位置を使っていない";
	}
}

// 決定性: 同じ入力から同じバイト(頂点・追加属性・クラスタ・DAG・木)。
TEST(MeshletCookTest, VertexUpdateIsDeterministic)
{
	const RenderMeshData source{ MakeShadedGridMesh(64, 1.5f, true) };
	RenderMeshData a{ source };
	RenderMeshData b{ source };
	BuildMeshlets(a, VertexUpdateOptions(1));
	BuildMeshlets(b, VertexUpdateOptions(1));
	ASSERT_GT(a.vertices.size(), source.vertices.size());
	ExpectSameCookOutput(a, b, "同じ入力");
}

// 使う段の指定: 段の数より大きい値は使わない設定と全バイト一致する(前の段の簡約は簡約前の頂点だけを見る = 従来と同じ入力)。
// 段 2 からなら、段 1 は動かさず(診断の段 1 は 0 グループ)段 2 以降で動かす。
TEST(MeshletCookTest, VertexUpdateStartsAtTheRequestedLevel)
{
	const RenderMeshData source{ MakeShadedGridMesh(64, 1.5f, true) };
	const std::vector<unsigned char> ring{ OuterRingLock(source, 64) };
	const auto withRing = [&](const uint32_t fromLevel)
	{
		MeshletBuildOptions options{ VertexUpdateOptions(fromLevel) };
		options.pinnedVertexLock = ring;
		return options;
	};
	RenderMeshData off{ source };
	BuildMeshlets(off, withRing(0));
	RenderMeshData late{ source };
	BuildMeshlets(late, withRing(100));
	ExpectSameCookOutput(off, late, "段 100 から(= 使わない)");

	RenderMeshData fromTwo{ source };
	MeshletBuildDiagnostics diagnostics{};
	MeshletBuildOptions options{ withRing(2) };
	options.diagnostics = &diagnostics;
	BuildMeshlets(fromTwo, options);
	ASSERT_GE(diagnostics.levels.size(), 3u);
	EXPECT_EQ(diagnostics.levels[1].groupsVertexUpdated, 0u);
	EXPECT_GT(diagnostics.levels[1].groupsProgressed, 0u);
	EXPECT_GT(diagnostics.levels[2].groupsVertexUpdated, 0u);
	EXPECT_GT(fromTwo.vertices.size(), source.vertices.size());
	EXPECT_EQ(CountDagGroupsWithBoundaryMismatch(fromTwo), 0u);
	// 段 1 の簡約の結果(全サブメッシュ。2 つ目のサブメッシュの段 1 は 1 つ目が頂点を足した後に作る)は使わない設定と同じ三角形。
	const auto level1Triangles = [](const RenderMeshData& mesh)
	{
		std::vector<std::array<uint32_t, 3>> triangles{};
		for (const MeshletDagGroup& group : mesh.dagGroups)
		{
			if (group.level != 0)
			{
				continue;
			}
			for (const uint32_t m : group.generated)
			{
				for (const std::array<uint32_t, 3>& t : ExpandTriangles(mesh, mesh.meshlets[m]))
				{
					triangles.push_back(t);
				}
			}
		}
		return triangles;
	};
	ASSERT_EQ(source.subMeshes.size(), 2u);
	EXPECT_EQ(level1Triangles(fromTwo), level1Triangles(off)) << "頂点を動かさない段 1 の結果が変わった";
}

// SkinnedMesh(BuildSkinnedMeshlets)と QEM の経路では使わない: 指定しても、指定しない cook とバイト一致し、頂点は増えない
// (SkinnedMesh はウェイトの並列配列と数が合ったまま)。
TEST(MeshletCookTest, VertexUpdateIsIgnoredForSkinnedAndQuadric)
{
	const RenderMeshData source{ MakeShadedGridMesh(48, 1.5f, false) };
	{
		RenderMeshData plain{ source };
		BuildMeshlets(plain, VertexUpdateOptions(0));
		SkinnedRenderMeshData skinned{};
		skinned.base = source;
		skinned.weights.resize(source.vertices.size(), SkinWeight{ { 0, 0, 0, 0 }, { 65535, 0, 0, 0 } });
		BuildSkinnedMeshlets(skinned, VertexUpdateOptions(1));
		EXPECT_EQ(skinned.base.vertices.size(), skinned.weights.size()) << "スキンの頂点とウェイトの数が合わない";
		ExpectSameCookOutput(skinned.base, plain, "SkinnedMesh");
	}
	{
		RenderMeshData quadric{ source };
		MeshletBuildOptions quadricOptions{};
		quadricOptions.quadricSimplify = true;
		BuildMeshlets(quadric, quadricOptions);
		RenderMeshData both{ source };
		MeshletBuildOptions bothOptions{ quadricOptions };
		bothOptions.vertexUpdateFromLevel = 1;
		BuildMeshlets(both, bothOptions);
		ExpectSameCookOutput(both, quadric, "QEM");
	}
}

namespace
{
	[[nodiscard]] MeshletBuildOptions ResolveOptions(const MeshletAttributeResolve mode, const uint32_t vertexUpdateFromLevel = 0)
	{
		MeshletBuildOptions options{};
		options.attributeResolve = mode;
		options.vertexUpdateFromLevel = vertexUpdateFromLevel;
		return options;
	}

	// 位置で溶接した三角形の列から RenderMeshData を作る(1 サブメッシュ)。法線は normalOf(位置)、接線は法線に直交する決定的な向き(w = +1)。
	template <typename NormalOf>
	[[nodiscard]] RenderMeshData MeshFromTriangles(const std::vector<std::array<std::array<float, 3>, 3>>& triangles, const NormalOf& normalOf)
	{
		RenderMeshData mesh{};
		std::map<std::array<float, 3>, uint32_t> indexOf{};
		float lo[3]{ FLT_MAX, FLT_MAX, FLT_MAX }, hi[3]{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
		for (const std::array<std::array<float, 3>, 3>& t : triangles)
		{
			for (const std::array<float, 3>& p : t)
			{
				const auto [found, inserted]{ indexOf.emplace(p, static_cast<uint32_t>(mesh.vertices.size())) };
				if (inserted)
				{
					StaticMeshVertex v{};
					std::memcpy(v.position, p.data(), sizeof(v.position));
					const std::array<float, 3> n{ normalOf(p) };
					std::memcpy(v.normal, n.data(), sizeof(v.normal));
					const bool useX{ std::fabs(n[0]) < 0.9f };
					const float axis[3]{ useX ? 1.0f : 0.0f, useX ? 0.0f : 1.0f, 0.0f };
					const float d{ axis[0] * n[0] + axis[1] * n[1] };
					float tangent[3]{ axis[0] - d * n[0], axis[1] - d * n[1], -d * n[2] };
					const float tl{ std::sqrt(tangent[0] * tangent[0] + tangent[1] * tangent[1] + tangent[2] * tangent[2]) };
					v.tangent[0] = tangent[0] / tl;
					v.tangent[1] = tangent[1] / tl;
					v.tangent[2] = tangent[2] / tl;
					v.tangent[3] = 1.0f;
					v.uv[0] = p[0] * 0.25f;
					v.uv[1] = p[2] * 0.25f;
					mesh.vertices.push_back(v);
					for (uint32_t k = 0; k < 3; ++k)
					{
						lo[k] = std::min(lo[k], p[k]);
						hi[k] = std::max(hi[k], p[k]);
					}
				}
				mesh.indices.push_back(found->second);
			}
		}
		mesh.subMeshes.push_back(StaticMeshSubMesh{ .firstIndex = 0, .indexCount = static_cast<uint32_t>(mesh.indices.size()), .materialSlot = 0 });
		mesh.boundsMin = Vector3f{ lo[0], lo[1], lo[2] };
		mesh.boundsMax = Vector3f{ hi[0], hi[1], hi[2] };
		return mesh;
	}

	// 辺の長さ 2 の硬いエッジの立方体(各面 cells × cells)。面ごとに頂点を持つ(辺の位置は面の数だけ複製され、法線はそれぞれの面の法線)。
	[[nodiscard]] RenderMeshData MakeHardEdgedCube(const uint32_t cells)
	{
		RenderMeshData cube{};
		const float step{ 2.0f / static_cast<float>(cells) };
		for (uint32_t axis = 0; axis < 3; ++axis)
		{
			for (const float sign : { -1.0f, 1.0f })
			{
				const uint32_t u{ (axis + 1) % 3 }, w{ (axis + 2) % 3 };
				const auto point = [&](const uint32_t i, const uint32_t j)
				{
					std::array<float, 3> p{};
					p[axis] = sign;
					p[u] = i == cells ? 1.0f : -1.0f + step * static_cast<float>(i); // 端は正確に ±1(面どうしで位置が一致する)
					p[w] = j == cells ? 1.0f : -1.0f + step * static_cast<float>(j);
					return p;
				};
				std::vector<std::array<std::array<float, 3>, 3>> triangles{};
				for (uint32_t j = 0; j < cells; ++j)
				{
					for (uint32_t i = 0; i < cells; ++i)
					{
						const std::array<float, 3> a{ point(i, j) }, b{ point(i + 1, j) }, c{ point(i, j + 1) }, d{ point(i + 1, j + 1) };
						// 外向きの巻き(u × w = axis の向き。sign が負なら逆順)。
						if (sign > 0.0f)
						{
							triangles.push_back({ a, b, d });
							triangles.push_back({ a, d, c });
						}
						else
						{
							triangles.push_back({ a, d, b });
							triangles.push_back({ a, c, d });
						}
					}
				}
				std::array<float, 3> normal{};
				normal[axis] = sign;
				const RenderMeshData face{ MeshFromTriangles(triangles, [&](const std::array<float, 3>&) { return normal; }) };
				const uint32_t base{ static_cast<uint32_t>(cube.vertices.size()) };
				cube.vertices.insert(cube.vertices.end(), face.vertices.begin(), face.vertices.end());
				for (const uint32_t index : face.indices)
				{
					cube.indices.push_back(base + index);
				}
			}
		}
		cube.subMeshes.push_back(StaticMeshSubMesh{ .firstIndex = 0, .indexCount = static_cast<uint32_t>(cube.indices.size()), .materialSlot = 0 });
		cube.boundsMin = Vector3f{ -1.0f, -1.0f, -1.0f };
		cube.boundsMax = Vector3f{ 1.0f, 1.0f, 1.0f };
		return cube;
	}

	// L 字に折った板: MakeGridMesh(cells × cells)の x ≤ fold を床(y = 0)、x > fold を x = fold に立てた壁(y = x − fold)にする。
	// 法線は位置ごとに隣接する三角形の面法線の面積重み付き和(床・壁の内側 = 面の法線、折り目 = 2 面の中間 45°)= 作り手が硬いエッジに
	// し忘れた折り目。陰影の傾きは折り目から 1 セル幅の帯の中だけ。折り目はグループの内側を通る(立方体の辺のように常にグループ境界にならない)。
	[[nodiscard]] RenderMeshData MakeFoldedSheet(const uint32_t cells, const uint32_t fold)
	{
		RenderMeshData mesh{ MakeGridMesh(cells, cells) };
		for (StaticMeshVertex& v : mesh.vertices)
		{
			const float x{ v.position[0] };
			if (x > static_cast<float>(fold))
			{
				v.position[0] = static_cast<float>(fold);
				v.position[1] = x - static_cast<float>(fold);
			}
		}
		std::vector<std::array<float, 3>> sum(mesh.vertices.size(), std::array<float, 3>{ 0.0f, 0.0f, 0.0f });
		for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
		{
			const std::array<uint32_t, 3> t{ mesh.indices[i], mesh.indices[i + 1], mesh.indices[i + 2] };
			const float* const a{ mesh.vertices[t[0]].position };
			const float* const b{ mesh.vertices[t[1]].position };
			const float* const c{ mesh.vertices[t[2]].position };
			const float u[3]{ b[0] - a[0], b[1] - a[1], b[2] - a[2] };
			const float w[3]{ c[0] - a[0], c[1] - a[1], c[2] - a[2] };
			const float n[3]{ u[1] * w[2] - u[2] * w[1], u[2] * w[0] - u[0] * w[2], u[0] * w[1] - u[1] * w[0] };
			for (const uint32_t v : t)
			{
				for (uint32_t k = 0; k < 3; ++k)
				{
					sum[v][k] += n[k];
				}
			}
		}
		for (size_t v = 0; v < mesh.vertices.size(); ++v)
		{
			const float l{ std::sqrt(sum[v][0] * sum[v][0] + sum[v][1] * sum[v][1] + sum[v][2] * sum[v][2]) };
			StaticMeshVertex& vertex{ mesh.vertices[v] };
			for (uint32_t k = 0; k < 3; ++k)
			{
				vertex.normal[k] = sum[v][k] / l;
			}
			// 接線 = z 軸(どの面の法線とも直交する)。
			vertex.tangent[0] = 0.0f;
			vertex.tangent[1] = 0.0f;
			vertex.tangent[2] = 1.0f;
			vertex.tangent[3] = 1.0f;
		}
		mesh.boundsMax = Vector3f{ static_cast<float>(fold), static_cast<float>(cells - fold), static_cast<float>(cells) };
		return mesh;
	}

	// 半径 1 の正二十面体を subdivisions 回分割した球(法線 = 位置の向き。継ぎ目なし)。
	[[nodiscard]] RenderMeshData MakeIcosphere(const uint32_t subdivisions)
	{
		const float t{ (1.0f + std::sqrt(5.0f)) * 0.5f };
		std::vector<std::array<float, 3>> v{ { -1, t, 0 }, { 1, t, 0 }, { -1, -t, 0 }, { 1, -t, 0 }, { 0, -1, t }, { 0, 1, t }, { 0, -1, -t }, { 0, 1, -t },
			{ t, 0, -1 }, { t, 0, 1 }, { -t, 0, -1 }, { -t, 0, 1 } };
		const auto unit = [](std::array<float, 3> p)
		{
			const float l{ std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]) };
			return std::array<float, 3>{ p[0] / l, p[1] / l, p[2] / l };
		};
		for (std::array<float, 3>& p : v)
		{
			p = unit(p);
		}
		const uint32_t faces[20][3]{ { 0, 11, 5 }, { 0, 5, 1 }, { 0, 1, 7 }, { 0, 7, 10 }, { 0, 10, 11 }, { 1, 5, 9 }, { 5, 11, 4 }, { 11, 10, 2 }, { 10, 7, 6 },
			{ 7, 1, 8 }, { 3, 9, 4 }, { 3, 4, 2 }, { 3, 2, 6 }, { 3, 6, 8 }, { 3, 8, 9 }, { 4, 9, 5 }, { 2, 4, 11 }, { 6, 2, 10 }, { 8, 6, 7 }, { 9, 8, 1 } };
		std::vector<std::array<std::array<float, 3>, 3>> triangles{};
		for (const auto& f : faces)
		{
			triangles.push_back({ v[f[0]], v[f[1]], v[f[2]] });
		}
		for (uint32_t s = 0; s < subdivisions; ++s)
		{
			std::vector<std::array<std::array<float, 3>, 3>> next{};
			for (const auto& tri : triangles)
			{
				const auto mid = [&](const std::array<float, 3>& a, const std::array<float, 3>& b)
				{
					return unit({ (a[0] + b[0]) * 0.5f, (a[1] + b[1]) * 0.5f, (a[2] + b[2]) * 0.5f });
				};
				const std::array<float, 3> ab{ mid(tri[0], tri[1]) }, bc{ mid(tri[1], tri[2]) }, ca{ mid(tri[2], tri[0]) };
				next.push_back({ tri[0], ab, ca });
				next.push_back({ tri[1], bc, ab });
				next.push_back({ tri[2], ca, bc });
				next.push_back({ ab, bc, ca });
			}
			triangles = std::move(next);
		}
		return MeshFromTriangles(triangles, [&](const std::array<float, 3>& p) { return unit(p); });
	}

	[[nodiscard]] std::array<float, 3> FaceNormalOf(const RenderMeshData& mesh, const std::array<uint32_t, 3>& t)
	{
		const float* const a{ mesh.vertices[t[0]].position };
		const float* const b{ mesh.vertices[t[1]].position };
		const float* const c{ mesh.vertices[t[2]].position };
		const float u[3]{ b[0] - a[0], b[1] - a[1], b[2] - a[2] };
		const float w[3]{ c[0] - a[0], c[1] - a[1], c[2] - a[2] };
		const float n[3]{ u[1] * w[2] - u[2] * w[1], u[2] * w[0] - u[0] * w[2], u[0] * w[1] - u[1] * w[0] };
		const float l{ std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]) };
		return l > 1.0e-12f ? std::array<float, 3>{ n[0] / l, n[1] / l, n[2] / l } : std::array<float, 3>{ 0.0f, 0.0f, 0.0f };
	}

	[[nodiscard]] float NormalDot(const RenderMeshData& mesh, const uint32_t v, const std::array<float, 3>& n)
	{
		const float* const m{ mesh.vertices[v].normal };
		return m[0] * n[0] + m[1] * n[1] + m[2] * n[2];
	}

	// 段 1 以上のクラスタ(DAG の発行)の三角形を f(三角形)で回す。
	template <typename F>
	void ForEachGeneratedTriangle(const RenderMeshData& mesh, const F& f)
	{
		for (const MeshletDagGroup& group : mesh.dagGroups)
		{
			for (const uint32_t m : group.generated)
			{
				for (const std::array<uint32_t, 3>& t : ExpandTriangles(mesh, mesh.meshlets[m]))
				{
					f(t);
				}
			}
		}
	}
}

// 属性の取り直し(MeshletBuildOptions::attributeResolve。MeshletCookQuality.md §18)は位置を変えず、Lock(グループ境界・サブメッシュ境界・
// pinnedVertexLock)の頂点を変えない: DAG の各グループで子と親の外周が位置で一致し(ひび割れなし)、固定した位置の角は元の頂点を参照し続ける。
// 元の頂点は書き換えず、足した頂点はどれもクラスタが参照し(使わない分は詰める)、法線は単位長・接線は法線に直交する単位長で w は元のまま。
// 診断の頂点の増分は実際の増分と一致する。1 点標本 / 範囲平均、頂点を動かす簡約との併用、色 + UV1、UV の継ぎ目のどれでも成り立つ。
// Lock を見ない・元の頂点を書き換える・詰めない・接線を直交化しないのどれでも落ちる。
TEST(MeshletCookTest, AttributeResolveKeepsDagWatertightAndLockedVertices)
{
	struct Case final
	{
		const char* label;
		MeshletAttributeResolve mode;
		uint32_t vertexUpdateFromLevel;
		uint32_t source; // 0 = 追加属性なし / 1 = 色 + UV1 / 2 = UV の継ぎ目
		bool feedback{ true }; // MeshletBuildOptions::attributeResolveFeedback
	};
	const Case cases[]{ { "1 点標本", MeshletAttributeResolve::Point, 0, 0 }, { "範囲平均", MeshletAttributeResolve::Fit, 0, 0 },
		{ "範囲平均 + 色 + UV1", MeshletAttributeResolve::Fit, 0, 1 }, { "範囲平均 + 継ぎ目", MeshletAttributeResolve::Fit, 0, 2 },
		{ "頂点を動かす + 範囲平均 + 色 + UV1", MeshletAttributeResolve::Fit, 1, 1 },
		{ "範囲平均(次の段へ渡さない)+ 継ぎ目", MeshletAttributeResolve::Fit, 0, 2, false },
		{ "頂点を動かす + 範囲平均(次の段へ渡さない)+ 色 + UV1", MeshletAttributeResolve::Fit, 1, 1, false } };
	const uint32_t cells{ 64 };
	for (const Case& c : cases)
	{
		const RenderMeshData source{ c.source == 2 ? MakeSeamGridMesh(cells, 1.5f) : MakeShadedGridMesh(cells, 1.5f, c.source == 1) };
		std::vector<unsigned char> pinned{ OuterRingLock(source, cells) };
		std::set<PositionKey> pinnedPositions{};
		for (size_t v = 0; v < source.vertices.size(); ++v)
		{
			const float x{ source.vertices[v].position[0] };
			if (x == 21.0f || x == 43.0f)
			{
				pinned[v] = meshopt_SimplifyVertex_Lock;
			}
			if (pinned[v] != 0)
			{
				pinnedPositions.insert(PositionOf(source, static_cast<uint32_t>(v)));
			}
		}
		std::map<std::array<float, 5>, uint32_t> sourceOfPositionUv{};
		for (uint32_t v = 0; v < static_cast<uint32_t>(source.vertices.size()); ++v)
		{
			const StaticMeshVertex& vertex{ source.vertices[v] };
			sourceOfPositionUv.emplace(std::array<float, 5>{ vertex.position[0], vertex.position[1], vertex.position[2], vertex.uv[0], vertex.uv[1] }, v);
		}
		RenderMeshData mesh{ source };
		MeshletBuildDiagnostics diagnostics{};
		MeshletBuildOptions options{ ResolveOptions(c.mode, c.vertexUpdateFromLevel) };
		options.attributeResolveFeedback = c.feedback;
		options.pinnedVertexLock = pinned;
		// 格子は 2 材質。接線の 45° の目安は DAG の切り口で揺れる(材質の重み 0 では「1 点標本」の 1 頂点が 54°。作業前の基準でも同じ型で落ちていた)ので、
		// この入力で確かめた材質の重み 0.5 に固定する(MeshletMultiMaterialClusters.md §9.1)。
		options.materialAttributeWeight = 0.5f;
		options.diagnostics = &diagnostics;
		BuildMeshlets(mesh, options);
		ASSERT_FALSE(mesh.dagGroups.empty()) << c.label;
		ASSERT_GT(mesh.vertices.size(), source.vertices.size()) << c.label << ": 取り直しが頂点を足していない";
		EXPECT_EQ(0, std::memcmp(mesh.vertices.data(), source.vertices.data(), source.vertices.size() * sizeof(StaticMeshVertex)))
			<< c.label << ": 元の頂点が書き換わった";
		EXPECT_EQ(mesh.indices, source.indices) << c.label;
		EXPECT_EQ(mesh.vertexAttributes.size(), c.source == 1 ? mesh.vertices.size() : 0u) << c.label;
		EXPECT_EQ(CountDagGroupsWithBoundaryMismatch(mesh), 0u) << c.label << ": グループの外周が変わった(ひび割れ)";

		std::vector<unsigned char> referenced(mesh.vertices.size(), 0);
		for (const uint32_t v : mesh.meshletVertices)
		{
			ASSERT_LT(v, mesh.vertices.size());
			referenced[v] = 1;
			if (c.vertexUpdateFromLevel == 0 && pinnedPositions.contains(PositionOf(mesh, v)))
			{
				EXPECT_LT(v, source.vertices.size()) << c.label << ": 固定した位置の角が取り直された(頂点 " << v << ")";
			}
		}
		for (size_t v = source.vertices.size(); v < mesh.vertices.size(); ++v)
		{
			EXPECT_EQ(referenced[v], 1u) << c.label << ": 足した頂点 " << v << " をどのクラスタも参照しない(詰めていない)";
			const StaticMeshVertex& vertex{ mesh.vertices[v] };
			const float nl{ std::sqrt(vertex.normal[0] * vertex.normal[0] + vertex.normal[1] * vertex.normal[1] + vertex.normal[2] * vertex.normal[2]) };
			EXPECT_NEAR(nl, 1.0f, 1.0e-4f) << c.label << ": 頂点 " << v;
			const float tl{ std::sqrt(vertex.tangent[0] * vertex.tangent[0] + vertex.tangent[1] * vertex.tangent[1] + vertex.tangent[2] * vertex.tangent[2]) };
			EXPECT_NEAR(tl, 1.0f, 1.0e-4f) << c.label << ": 頂点 " << v;
			const float dot{ vertex.tangent[0] * vertex.normal[0] + vertex.tangent[1] * vertex.normal[1] + vertex.tangent[2] * vertex.normal[2] };
			EXPECT_NEAR(dot, 0.0f, 1.0e-4f) << c.label << ": 頂点 " << v << " の接線が法線に直交しない";
			EXPECT_TRUE(vertex.tangent[3] == 1.0f || vertex.tangent[3] == -1.0f) << c.label;
			if (c.vertexUpdateFromLevel == 0)
			{
				// 取り直しだけの頂点は複製元と位置・UV が同じ。w(MikkTSpace の符号)は複製元のまま、接線の向きは複製元から大きく外れない
				// (滑らかな起伏 = 元の面の接線の補間を法線に直交化した値)。
				const auto sourceIt{ sourceOfPositionUv.find({ vertex.position[0], vertex.position[1], vertex.position[2], vertex.uv[0], vertex.uv[1] }) };
				ASSERT_NE(sourceIt, sourceOfPositionUv.end()) << c.label << ": 頂点 " << v << " の複製元が無い(位置か UV が変わった)";
				const StaticMeshVertex& original{ source.vertices[sourceIt->second] };
				EXPECT_EQ(vertex.tangent[3], original.tangent[3]) << c.label << ": 頂点 " << v << " の接線の w が複製元と違う";
				const float tangentDot{ vertex.tangent[0] * original.tangent[0] + vertex.tangent[1] * original.tangent[1] + vertex.tangent[2] * original.tangent[2] };
				EXPECT_GT(tangentDot, std::cos(Math::DegreesToRadians(45.0f))) << c.label << ": 頂点 " << v << " の接線が複製元から 45° 以上外れた";
			}
		}
		if (c.vertexUpdateFromLevel != 0)
		{
			// 頂点を動かす簡約との併用でも、固定した位置は残る(取り直しで足した頂点は位置を変えない = 元の位置にある)。
			for (const uint32_t v : mesh.meshletVertices)
			{
				if (v >= source.vertices.size() && pinnedPositions.contains(PositionOf(mesh, v)))
				{
					ADD_FAILURE() << c.label << ": 固定した位置に足した頂点 " << v << " がある";
					break;
				}
			}
		}
		for (const MeshletCullInfo& info : mesh.meshletCullInfo)
		{
			if (info.parentError < FLT_MAX)
			{
				EXPECT_GE(info.parentError, info.lodError) << c.label << ": 誤差が単調でない";
			}
		}
		uint64_t corners{ 0 }, appended{ 0 };
		for (const MeshletBuildLevelDiagnostics& level : diagnostics.levels)
		{
			corners += level.attributeResolveCorners;
			appended += level.attributeResolveAppendedVertices;
		}
		EXPECT_GT(corners, 0u) << c.label;
		EXPECT_EQ(diagnostics.attributeResolveKeptVertices, mesh.vertices.size() - source.vertices.size()) << c.label;
		if (c.vertexUpdateFromLevel == 0)
		{
			EXPECT_GE(appended, diagnostics.attributeResolveKeptVertices) << c.label;
		}
		EXPECT_EQ(diagnostics.attributeResolveMeshes, 1u) << c.label;
		EXPECT_EQ(diagnostics.levels.empty() ? 0u : diagnostics.levels[0].attributeResolveCorners, 0u) << c.label << ": LOD0 は取り直さない";
	}
}

// 決定性: 同じ入力から同じバイト(頂点・追加属性・クラスタ・DAG・木)。
TEST(MeshletCookTest, AttributeResolveIsDeterministic)
{
	const RenderMeshData source{ MakeShadedGridMesh(64, 1.5f, true) };
	for (const MeshletAttributeResolve mode : { MeshletAttributeResolve::Point, MeshletAttributeResolve::Fit })
	{
		RenderMeshData a{ source };
		RenderMeshData b{ source };
		BuildMeshlets(a, ResolveOptions(mode, 1));
		BuildMeshlets(b, ResolveOptions(mode, 1));
		ASSERT_GT(a.vertices.size(), source.vertices.size());
		ExpectSameCookOutput(a, b, mode == MeshletAttributeResolve::Point ? "1 点標本" : "範囲平均");
	}
}

// 硬いエッジ: 面ごとに頂点を持つ立方体を簡約すると、Permissive の簡約は硬いエッジをまたいで潰すことがある(隣の面の法線の頂点を参照する三角形)。
// 取り直しは段 1 以上のどの角の法線も「自分の三角形の面の法線」にする(候補を同じ向きの面に絞るので、直交する隣の面は拾わない。
// 90° 違う角は溶接しない)。辺の上の角で数える(取り直さない cook の値も印字する)。
// 注: この形では簡約が辺をまたいで潰さない(取り直さない cook も全部の角が自分の面の法線)ので、取り直しが「自分の面を壊さない」ことの検査。
// 裏の面を拾う誤りは IgnoresBackFacingSource、分けない誤りは SplitsFoldedSheetCrease が見る。
TEST(MeshletCookTest, AttributeResolveSplitsHardCubeEdges)
{
	const RenderMeshData source{ MakeHardEdgedCube(24) };
	const auto onEdge = [](const float* p)
	{
		uint32_t extremes{ 0 };
		for (uint32_t k = 0; k < 3; ++k)
		{
			extremes += std::fabs(p[k]) == 1.0f ? 1u : 0u;
		}
		return extremes >= 2;
	};
	struct Result final
	{
		uint64_t corners{ 0 };
		uint64_t aligned{ 0 };
	};
	const auto measure = [&](const MeshletAttributeResolve mode)
	{
		RenderMeshData mesh{ source };
		BuildMeshlets(mesh, ResolveOptions(mode));
		EXPECT_FALSE(mesh.dagGroups.empty());
		Result result{};
		ForEachGeneratedTriangle(mesh, [&](const std::array<uint32_t, 3>& t)
		{
			const std::array<float, 3> face{ FaceNormalOf(mesh, t) };
			if (face[0] == 0.0f && face[1] == 0.0f && face[2] == 0.0f)
			{
				return;
			}
			for (const uint32_t v : t)
			{
				if (onEdge(mesh.vertices[v].position))
				{
					++result.corners;
					result.aligned += NormalDot(mesh, v, face) >= std::cos(Math::DegreesToRadians(1.0f)) ? 1u : 0u;
				}
			}
		});
		EXPECT_EQ(CountDagGroupsWithBoundaryMismatch(mesh), 0u);
		return result;
	};
	const Result off{ measure(MeshletAttributeResolve::Off) };
	const Result point{ measure(MeshletAttributeResolve::Point) };
	const Result fit{ measure(MeshletAttributeResolve::Fit) };
	std::printf("[resolve] cube edge corners aligned with own face (<1 deg): off %" PRIu64 "/%" PRIu64 " point %" PRIu64 "/%" PRIu64 " fit %" PRIu64 "/%" PRIu64 "\n",
		static_cast<uint64_t>(off.aligned), static_cast<uint64_t>(off.corners), static_cast<uint64_t>(point.aligned),
		static_cast<uint64_t>(point.corners), static_cast<uint64_t>(fit.aligned), static_cast<uint64_t>(fit.corners));
	ASSERT_GT(point.corners, 0u);
	ASSERT_GT(fit.corners, 0u);
	EXPECT_EQ(point.aligned, point.corners) << "1 点標本: 辺の角に自分の面でない法線が残った";
	EXPECT_EQ(fit.aligned, fit.corners) << "範囲平均: 辺の角に自分の面でない法線が残った";
}

// 硬いエッジを作る: 折り目の法線を 45° にした L 字の板(陰影の傾きは折り目から 1 セル幅の帯の中だけ)を粗くすると、折り目に接する大きな
// 三角形の角の範囲はほぼ自分の面になる。範囲平均は折り目の頂点の角を面ごとの法線に分ける(= 硬いエッジ。分けた頂点が出る)。折り目の上の角の
// 法線は、取り直さない cook(45° のまま)より自分の面の法線に近い。溶接を常にする(分けない)と落ちる。
TEST(MeshletCookTest, AttributeResolveSplitsFoldedSheetCrease)
{
	const uint32_t fold{ 21 };
	const RenderMeshData source{ MakeFoldedSheet(64, fold) };
	const auto measure = [&](const MeshletAttributeResolve mode, uint64_t& split)
	{
		RenderMeshData mesh{ source };
		MeshletBuildDiagnostics diagnostics{};
		MeshletBuildOptions options{ ResolveOptions(mode) };
		// 法線を簡約の属性から外す(既定の重みでは簡約が折り目の 1 セル幅の帯を残すので、折り目に接する三角形が細いまま = 角の範囲が帯の中)。
		options.normalAttributeWeight = 0.0f;
		options.diagnostics = &diagnostics;
		BuildMeshlets(mesh, options);
		EXPECT_FALSE(mesh.dagGroups.empty());
		split = 0;
		for (const MeshletBuildLevelDiagnostics& level : diagnostics.levels)
		{
			split += level.attributeResolveSplitVertices;
		}
		double sum{ 0.0 };
		uint64_t corners{ 0 };
		ForEachGeneratedTriangle(mesh, [&](const std::array<uint32_t, 3>& t)
		{
			const std::array<float, 3> face{ FaceNormalOf(mesh, t) };
			for (const uint32_t v : t)
			{
				const float* const p{ mesh.vertices[v].position };
				if (p[0] == static_cast<float>(fold) && p[1] == 0.0f)
				{
					++corners;
					sum += Math::RadiansToDegrees(std::acos(std::clamp(NormalDot(mesh, v, face), -1.0f, 1.0f)));
				}
			}
		});
		EXPECT_EQ(CountDagGroupsWithBoundaryMismatch(mesh), 0u);
		return corners > 0 ? sum / static_cast<double>(corners) : 0.0;
	};
	uint64_t splitOff{ 0 }, splitFit{ 0 };
	const double off{ measure(MeshletAttributeResolve::Off, splitOff) };
	const double fit{ measure(MeshletAttributeResolve::Fit, splitFit) };
	std::printf("[resolve] folded sheet: mean angle of crease corners to own face: off %.1f fit %.1f deg | split %" PRIu64 "\n", off, fit,
		static_cast<uint64_t>(splitFit));
	EXPECT_GT(splitFit, 0u) << "折り目の頂点を面ごとに分けていない";
	EXPECT_LT(fit, off * 0.75) << "折り目の角の法線が自分の面へ寄っていない";
}

// 滑らかな球: 取り直した法線は溶接の角度以内に収まるので、頂点を分けない(硬いエッジを作らない)。角の法線は球の法線(位置の向き)から大きく
// 外れない。溶接しない(角ごとに別の頂点)と落ちる。
TEST(MeshletCookTest, AttributeResolveWeldsSmoothSphere)
{
	const RenderMeshData source{ MakeIcosphere(5) };
	for (const MeshletAttributeResolve mode : { MeshletAttributeResolve::Point, MeshletAttributeResolve::Fit })
	{
		const char* const label{ mode == MeshletAttributeResolve::Point ? "1 点標本" : "範囲平均" };
		RenderMeshData mesh{ source };
		MeshletBuildDiagnostics diagnostics{};
		MeshletBuildOptions options{ ResolveOptions(mode) };
		options.diagnostics = &diagnostics;
		BuildMeshlets(mesh, options);
		ASSERT_FALSE(mesh.dagGroups.empty()) << label;
		uint64_t corners{ 0 }, split{ 0 };
		for (const MeshletBuildLevelDiagnostics& level : diagnostics.levels)
		{
			corners += level.attributeResolveCorners;
			split += level.attributeResolveSplitVertices;
		}
		EXPECT_GT(corners, 0u) << label;
		EXPECT_EQ(split, 0u) << label << ": 滑らかな球で頂点を分けた";
		float worst{ 1.0f };
		ForEachGeneratedTriangle(mesh, [&](const std::array<uint32_t, 3>& t)
		{
			for (const uint32_t v : t)
			{
				const float* const p{ mesh.vertices[v].position };
				const float l{ std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]) };
				worst = std::min(worst, NormalDot(mesh, v, { p[0] / l, p[1] / l, p[2] / l }));
			}
		});
		std::printf("[resolve] sphere %s: worst corner normal vs sphere normal %.1f deg\n", label, Math::RadiansToDegrees(std::acos(std::clamp(worst, -1.0f, 1.0f))));
		EXPECT_GT(worst, std::cos(Math::DegreesToRadians(30.0f))) << label;
	}
}

// 薄い板(表と裏の 2 枚の面が 1 mm 離れて向かい合う)でも、取り直しは裏の面を拾わない: 段 1 以上の三角形のどの角の法線も、自分の三角形の面の
// 法線と同じ半球にある。候補の面を同じ向きに絞らないと落ちる。
TEST(MeshletCookTest, AttributeResolveIgnoresBackFacingSource)
{
	std::vector<std::array<std::array<float, 3>, 3>> triangles{};
	const uint32_t cells{ 48 };
	for (uint32_t z = 0; z < cells; ++z)
	{
		for (uint32_t x = 0; x < cells; ++x)
		{
			const auto at = [&](const uint32_t i, const uint32_t j, const float y)
			{
				const float fx{ static_cast<float>(i) * 0.1f }, fz{ static_cast<float>(j) * 0.1f };
				return std::array<float, 3>{ fx, y + 0.05f * std::sin(fx * 3.0f) * std::cos(fz * 3.0f), fz };
			};
			// 表(上向き)
			triangles.push_back({ at(x, z, 0.001f), at(x, z + 1, 0.001f), at(x + 1, z, 0.001f) });
			triangles.push_back({ at(x + 1, z, 0.001f), at(x, z + 1, 0.001f), at(x + 1, z + 1, 0.001f) });
			// 裏(下向き)
			triangles.push_back({ at(x, z, 0.0f), at(x + 1, z, 0.0f), at(x, z + 1, 0.0f) });
			triangles.push_back({ at(x + 1, z, 0.0f), at(x + 1, z + 1, 0.0f), at(x, z + 1, 0.0f) });
		}
	}
	// 法線: 表は上・裏は下(位置の y で見分ける。起伏の傾きは小さいので向きだけで十分)。
	RenderMeshData source{ MeshFromTriangles(triangles, [](const std::array<float, 3>& p)
	{
		const float base{ 0.05f * std::sin(p[0] * 3.0f) * std::cos(p[2] * 3.0f) };
		return p[1] > base + 0.0005f ? std::array<float, 3>{ 0.0f, 1.0f, 0.0f } : std::array<float, 3>{ 0.0f, -1.0f, 0.0f };
	}) };
	for (const MeshletAttributeResolve mode : { MeshletAttributeResolve::Point, MeshletAttributeResolve::Fit })
	{
		RenderMeshData mesh{ source };
		MeshletBuildDiagnostics diagnostics{};
		MeshletBuildOptions options{ ResolveOptions(mode) };
		options.diagnostics = &diagnostics;
		BuildMeshlets(mesh, options);
		ASSERT_FALSE(mesh.dagGroups.empty());
		uint64_t corners{ 0 }, flipped{ 0 };
		ForEachGeneratedTriangle(mesh, [&](const std::array<uint32_t, 3>& t)
		{
			const std::array<float, 3> face{ FaceNormalOf(mesh, t) };
			if (face[0] == 0.0f && face[1] == 0.0f && face[2] == 0.0f)
			{
				return;
			}
			for (const uint32_t v : t)
			{
				++corners;
				flipped += NormalDot(mesh, v, face) <= 0.0f ? 1u : 0u;
			}
		});
		EXPECT_GT(corners, 0u);
		EXPECT_EQ(flipped, 0u) << (mode == MeshletAttributeResolve::Point ? "1 点標本" : "範囲平均") << ": 裏の面の法線を拾った角 " << flipped << " / " << corners;
	}
}

// SkinnedMesh(BuildSkinnedMeshlets)と QEM の経路では使わない: 指定しても、指定しない cook とバイト一致する(頂点は増えない)。
// 集合体は FoliageMeshletTest.AggregateModeIgnoresAttributeResolve。
TEST(MeshletCookTest, AttributeResolveIsIgnoredForSkinnedAndQuadric)
{
	const RenderMeshData source{ MakeShadedGridMesh(48, 1.5f, false) };
	{
		RenderMeshData plain{ source };
		BuildMeshlets(plain, MeshletBuildOptions{});
		SkinnedRenderMeshData skinned{};
		skinned.base = source;
		skinned.weights.resize(source.vertices.size(), SkinWeight{ { 0, 0, 0, 0 }, { 65535, 0, 0, 0 } });
		BuildSkinnedMeshlets(skinned, ResolveOptions(MeshletAttributeResolve::Fit));
		EXPECT_EQ(skinned.base.vertices.size(), skinned.weights.size()) << "スキンの頂点とウェイトの数が合わない";
		ExpectSameCookOutput(skinned.base, plain, "SkinnedMesh");
	}
	{
		RenderMeshData quadric{ source };
		MeshletBuildOptions quadricOptions{};
		quadricOptions.quadricSimplify = true;
		BuildMeshlets(quadric, quadricOptions);
		RenderMeshData both{ source };
		MeshletBuildOptions bothOptions{ quadricOptions };
		bothOptions.attributeResolve = MeshletAttributeResolve::Fit;
		BuildMeshlets(both, bothOptions);
		ExpectSameCookOutput(both, quadric, "QEM");
	}
}

// ---- ウェッジごとの属性二次形式の簡約(MeshletBuildOptions::simplifier = Hoppe。MeshletCookQuality.md §19) ----
namespace
{
	[[nodiscard]] MeshletBuildOptions HoppeOptions()
	{
		MeshletBuildOptions options{};
		options.simplifier = MeshletSimplifier::Hoppe;
		return options;
	}

	[[nodiscard]] double TriangleAreaSum(const RenderMeshData& mesh, const std::vector<uint32_t>& indices)
	{
		double area{ 0.0 };
		for (size_t i = 0; i + 2 < indices.size(); i += 3)
		{
			const float* const a{ mesh.vertices[indices[i]].position };
			const float* const b{ mesh.vertices[indices[i + 1]].position };
			const float* const c{ mesh.vertices[indices[i + 2]].position };
			const double u[3]{ static_cast<double>(b[0]) - a[0], static_cast<double>(b[1]) - a[1], static_cast<double>(b[2]) - a[2] };
			const double w[3]{ static_cast<double>(c[0]) - a[0], static_cast<double>(c[1]) - a[1], static_cast<double>(c[2]) - a[2] };
			const double n[3]{ u[1] * w[2] - u[2] * w[1], u[2] * w[0] - u[0] * w[2], u[0] * w[1] - u[1] * w[0] };
			area += 0.5 * std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
		}
		return area;
	}

	// 位置の代表(座標のビット列が同じ = 同じ代表)。
	[[nodiscard]] std::vector<uint32_t> ExactPositionRemap(const RenderMeshData& mesh)
	{
		std::vector<uint32_t> remap(mesh.vertices.size());
		std::map<PositionKey, uint32_t> seen{};
		for (uint32_t v = 0; v < mesh.vertices.size(); ++v)
		{
			remap[v] = seen.emplace(PositionOf(mesh, v), v).first->second;
		}
		return remap;
	}
}

// DAG に組み込んだとき: グループ境界・サブメッシュ境界・pinnedVertexLock(固定)は動かない = 各グループで子と親の外周が位置で一致する
// (ひび割れなし)。元の頂点は書き換えず、足した頂点はどれもクラスタが参照し、法線は単位長・接線は法線に直交する単位長で w は元のまま。
// 誤差は単調(親 ≥ 子)、境界は描く形を覆う。色 + UV1、UV の継ぎ目でも成り立つ。
TEST(MeshletCookTest, HoppeKeepsDagWatertightAndLockedVertices)
{
	for (const uint32_t variant : { 0u, 1u, 2u })
	{
		const char* const label{ variant == 0 ? "追加属性なし" : variant == 1 ? "色 + UV1 あり" : "UV の継ぎ目あり" };
		const uint32_t cells{ 64 };
		const RenderMeshData source{ variant == 2 ? MakeSeamGridMesh(cells, 1.5f) : MakeShadedGridMesh(cells, 1.5f, variant == 1) };
		std::vector<unsigned char> pinned{ OuterRingLock(source, cells) };
		std::set<PositionKey> pinnedPositions{};
		for (uint32_t z = 0; z <= cells; ++z)
		{
			const uint32_t v{ z * (cells + 1) + 21u };
			pinned[v] = meshopt_SimplifyVertex_Lock;
			pinnedPositions.insert(PositionOf(source, v));
		}
		RenderMeshData mesh{ source };
		MeshletBuildDiagnostics diagnostics{};
		MeshletBuildOptions options{ HoppeOptions() };
		options.pinnedVertexLock = pinned;
		options.diagnostics = &diagnostics;
		BuildMeshlets(mesh, options);
		ASSERT_FALSE(mesh.dagGroups.empty()) << label;
		ASSERT_GT(mesh.vertices.size(), source.vertices.size()) << label << ": 頂点を足していない";
		EXPECT_EQ(0, std::memcmp(mesh.vertices.data(), source.vertices.data(), source.vertices.size() * sizeof(StaticMeshVertex)))
			<< label << ": 元の頂点が書き換わった";
		EXPECT_EQ(mesh.vertexAttributes.size(), variant == 1 ? mesh.vertices.size() : 0u) << label;
		EXPECT_EQ(CountDagGroupsWithBoundaryMismatch(mesh), 0u) << label << ": グループの外周が変わった(ひび割れ)";
		std::vector<unsigned char> referenced(mesh.vertices.size(), 0);
		for (const uint32_t v : mesh.meshletVertices)
		{
			ASSERT_LT(v, mesh.vertices.size());
			referenced[v] = 1;
		}
		for (size_t v = source.vertices.size(); v < mesh.vertices.size(); ++v)
		{
			EXPECT_EQ(referenced[v], 1u) << label << ": 足した頂点 " << v << " をどのクラスタも参照しない";
			const StaticMeshVertex& x{ mesh.vertices[v] };
			const float nl{ std::sqrt(x.normal[0] * x.normal[0] + x.normal[1] * x.normal[1] + x.normal[2] * x.normal[2]) };
			EXPECT_NEAR(nl, 1.0f, 1.0e-4f) << label << ": 頂点 " << v << " の法線が単位長でない";
			const float dot{ x.tangent[0] * x.normal[0] + x.tangent[1] * x.normal[1] + x.tangent[2] * x.normal[2] };
			EXPECT_NEAR(dot, 0.0f, 1.0e-4f) << label << ": 頂点 " << v << " の接線が法線に直交していない";
			EXPECT_TRUE(x.tangent[3] == 1.0f || x.tangent[3] == -1.0f) << label;
		}
		for (const MeshletCullInfo& info : mesh.meshletCullInfo)
		{
			if (info.parentError < FLT_MAX)
			{
				EXPECT_GE(info.parentError, info.lodError) << label << ": 誤差が単調でない";
			}
		}
		ExpectBoundsCoverDrawnGeometry(mesh, label);
		// 固定した列は、それを含むグループの親の段にも同じ位置で残る。
		uint32_t checkedGroups{ 0 };
		for (const MeshletDagGroup& group : mesh.dagGroups)
		{
			std::set<PositionKey> memberPinned{};
			for (const std::array<PositionKey, 3>& t : PositionTrianglesOf(mesh, group.members))
			{
				for (const PositionKey& p : t)
				{
					if (pinnedPositions.contains(p))
					{
						memberPinned.insert(p);
					}
				}
			}
			std::set<PositionKey> generatedPositions{};
			for (const std::array<PositionKey, 3>& t : PositionTrianglesOf(mesh, group.generated))
			{
				generatedPositions.insert(t.begin(), t.end());
			}
			for (const PositionKey& p : memberPinned)
			{
				EXPECT_TRUE(generatedPositions.contains(p)) << label << ": 固定した頂点が親の段で消えた / 動いた";
			}
			checkedGroups += memberPinned.empty() ? 0u : 1u;
		}
		EXPECT_GT(checkedGroups, 0u) << label;
		uint64_t groupsSimplified{ 0 };
		for (const MeshletBuildLevelDiagnostics& level : diagnostics.levels)
		{
			groupsSimplified += level.groupsVertexUpdated;
		}
		EXPECT_GT(groupsSimplified, 0u) << label << ": ウェッジごとの簡約を使っていない";
		EXPECT_EQ(diagnostics.vertexUpdateKeptVertices, mesh.vertices.size() - source.vertices.size()) << label;
	}
}

// §55: Hoppe でも全体 DAG(wholeMeshDagForHoppe)。2 材質の格子で、粗い段に材質をまたぐクラスタ(範囲表あり・有効)ができ、根は従来経路
// (Hoppe の既定 = サブメッシュごと)より減る。足した頂点を含む三角形にも材質が付く(範囲表が全三角形を覆う)。
// 水密: Hoppe は開いた縁(格子の外周)の頂点も動かす(隣が無いのでひび割れではない)。外周に触れる辺を除いた各グループの外周が簡約の前後で一致する
// (= 材質の境目を含む内側にひび割れが無い)。注: テスト専用の固定(pinnedVertexLock)は全体 DAG の Hoppe では外周の一部の頂点に効かない
// (従来経路では効く。原因は未確認。cook は pinnedVertexLock を使わない)ので、外周を固定して比べる形は使わない。
TEST(MeshletCookTest, HoppeWholeMeshDagKeepsTablesAndWatertight)
{
	constexpr uint32_t cells{ 48 };
	const auto build = [](const bool whole)
	{
		RenderMeshData mesh{ MakeGridMesh(cells, cells, 1.5f) };
		MeshletBuildOptions options{};
		options.simplifier = MeshletSimplifier::Hoppe;
		options.wholeMeshDagForHoppe = whole;
		BuildMeshlets(mesh, options);
		return mesh;
	};
	const RenderMeshData whole{ build(true) };
	const RenderMeshData legacy{ build(false) };
	ASSERT_FALSE(whole.meshlets.empty());
	std::string tableError{};
	EXPECT_TRUE(ValidateMeshletMaterialTables(Span<const StaticMeshMeshlet>{ whole.meshlets.data(), whole.meshlets.size() },
		Span<const uint32_t>{ whole.meshletTriangles.data(), whole.meshletTriangles.size() }, 0, 3, &tableError)) << tableError;
	uint32_t multiMaterial{ 0 };
	for (const StaticMeshMeshlet& meshlet : whole.meshlets)
	{
		ASSERT_EQ(TriangleSlotsOf(whole, meshlet).size(), TriCountOf(meshlet)) << "範囲表が三角形を覆わない";
		multiMaterial += MeshletIsMultiMaterial(meshlet) ? 1u : 0u;
	}
	EXPECT_GT(multiMaterial, 0u) << "Hoppe の全体 DAG に材質をまたぐクラスタが無い";
	EXPECT_GT(whole.vertices.size(), MakeGridMesh(cells, cells, 1.5f).vertices.size()) << "前提: Hoppe が頂点を足す";
	// 外周(x か z が 0 / cells から 0.25 以内)に触れる辺を除いて、グループの子と親の外周を比べる。
	const auto interiorMismatches = [&](const RenderMeshData& mesh)
	{
		const auto nearRing = [&](const PositionKey& p)
		{
			const float limit{ static_cast<float>(cells) - 0.25f };
			return p[0] < 0.25f || p[0] > limit || p[2] < 0.25f || p[2] > limit;
		};
		const auto interior = [&](const std::set<PositionEdge>& edges)
		{
			std::set<PositionEdge> out{};
			for (const PositionEdge& e : edges)
			{
				if (!nearRing(e.first) && !nearRing(e.second))
				{
					out.insert(e);
				}
			}
			return out;
		};
		uint32_t mismatched{ 0 };
		for (const MeshletDagGroup& group : mesh.dagGroups)
		{
			mismatched += interior(BoundaryEdgesOf(PositionTrianglesOf(mesh, group.members)))
				== interior(BoundaryEdgesOf(PositionTrianglesOf(mesh, group.generated))) ? 0u : 1u;
		}
		return mismatched;
	};
	std::printf("[hoppewhole] 内側の外周の不一致 全体 %u / 従来 %u、根 全体 %u / 従来 %u\n", interiorMismatches(whole), interiorMismatches(legacy),
		ComputeMeshletDagMetrics(whole).rootClusterCount, ComputeMeshletDagMetrics(legacy).rootClusterCount);
	EXPECT_EQ(interiorMismatches(whole), 0u) << "材質の境目を含む内側にひび割れがある";
	EXPECT_EQ(interiorMismatches(legacy), 0u);
	EXPECT_LT(ComputeMeshletDagMetrics(whole).rootClusterCount, ComputeMeshletDagMetrics(legacy).rootClusterCount);
	for (const StaticMeshMeshlet& meshlet : legacy.meshlets)
	{
		EXPECT_FALSE(MeshletIsMultiMaterial(meshlet)) << "既定の Hoppe は従来経路のまま";
	}
}

// 直接呼ぶとき: Lock の頂点は index も位置も元のまま(足した頂点にならない)で、出力から消えない。
TEST(MeshletCookTest, HoppeKeepsLockedVerticesUntouched)
{
	const uint32_t cells{ 32 };
	RenderMeshData mesh{ MakeShadedGridMesh(cells, 1.5f, false) };
	const size_t sourceVertices{ mesh.vertices.size() };
	std::vector<uint32_t> remap{ ExactPositionRemap(mesh) };
	std::vector<unsigned char> lock(mesh.vertices.size(), 0);
	std::set<uint32_t> locked{};
	for (uint32_t z = 0; z <= cells; ++z)
	{
		const uint32_t v{ z * (cells + 1) + 11u };
		lock[v] = meshopt_SimplifyVertex_Lock;
		locked.insert(v);
	}
	const RenderMeshData before{ mesh };
	const HoppeSimplifyResult result{ SimplifyHoppe(mesh, remap, lock, mesh.indices, HoppeSimplifySettings{}, mesh.indices.size() / 8 / 3 * 3) };
	ASSERT_LT(result.indices.size(), before.indices.size());
	EXPECT_EQ(remap.size(), mesh.vertices.size());
	std::set<uint32_t> lockedPositionsSeen{};
	for (const uint32_t v : result.indices)
	{
		ASSERT_LT(v, mesh.vertices.size());
		const PositionKey p{ PositionOf(mesh, v) };
		for (const uint32_t l : locked)
		{
			if (PositionOf(before, l) == p)
			{
				EXPECT_EQ(v, l) << "固定した位置の角が別の頂点(足した頂点)を参照した";
				lockedPositionsSeen.insert(l);
			}
		}
	}
	EXPECT_EQ(lockedPositionsSeen.size(), locked.size()) << "固定した頂点が出力から消えた";
	EXPECT_EQ(0, std::memcmp(mesh.vertices.data(), before.vertices.data(), sourceVertices * sizeof(StaticMeshVertex))) << "元の頂点が書き換わった";

	// 部品を消す縮約でも固定した頂点は消えない: 独立した三角形 ABC の C だけを固定し、全頂点を固定した三角形 DEF と合わせて 1 枚まで簡約しても、
	// C は出力に残る(部品の削除は固定した頂点を最後の三角形ごと消さない)。
	RenderMeshData parts{};
	const float corners[6][3]{ { 0, 0, 0 }, { 1, 0, 0 }, { 0, 0, 1 }, { 5, 0, 0 }, { 6, 0, 0 }, { 5, 0, 1 } };
	for (const auto& c : corners)
	{
		StaticMeshVertex v{};
		std::memcpy(v.position, c, sizeof(v.position));
		v.normal[1] = 1.0f;
		v.tangent[0] = 1.0f;
		v.tangent[3] = 1.0f;
		parts.vertices.push_back(v);
	}
	parts.indices = { 0, 2, 1, 3, 5, 4 };
	std::vector<uint32_t> partsRemap{ ExactPositionRemap(parts) };
	const std::vector<unsigned char> partsLock{ 0, 0, meshopt_SimplifyVertex_Lock, meshopt_SimplifyVertex_Lock, meshopt_SimplifyVertex_Lock,
		meshopt_SimplifyVertex_Lock };
	const HoppeSimplifyResult partsResult{ SimplifyHoppe(parts, partsRemap, partsLock, parts.indices, HoppeSimplifySettings{}, 3) };
	EXPECT_NE(std::find(partsResult.indices.begin(), partsResult.indices.end(), 2u), partsResult.indices.end()) << "部品の削除で固定した頂点が消えた";

	// 固定した端点も消えない: 同じ平面の三角形 ABC と CDE が C だけを共有し、A だけを固定して 1 枚まで簡約しても A は残る
	// (AB を潰すと ABC が消えて A が三角形を失う。第 3 頂点 C は CDE で生き残るので、部品の削除の判定だけでは拾えない)。
	RenderMeshData fan{};
	const float fanCorners[5][3]{ { 0, 0, 0 }, { 1, 0, 0 }, { 1, 0, 1 }, { 2, 0, 1 }, { 2, 0, 2 } };
	for (const auto& c : fanCorners)
	{
		StaticMeshVertex v{};
		std::memcpy(v.position, c, sizeof(v.position));
		v.normal[1] = 1.0f;
		v.tangent[0] = 1.0f;
		v.tangent[3] = 1.0f;
		fan.vertices.push_back(v);
	}
	fan.indices = { 0, 2, 1, 2, 4, 3 };
	std::vector<uint32_t> fanRemap{ ExactPositionRemap(fan) };
	const std::vector<unsigned char> fanLock{ meshopt_SimplifyVertex_Lock, 0, 0, 0, 0 };
	HoppeSimplifySettings flat{};
	flat.normalScale = 0.0f;
	flat.uvScale = 0.0f;
	flat.uv1Scale = 0.0f;
	flat.colorScale = 0.0f;
	flat.boundaryWeight = 0.0f;
	flat.seamWeight = 0.0f;
	const HoppeSimplifyResult fanResult{ SimplifyHoppe(fan, fanRemap, fanLock, fan.indices, flat, 3) };
	EXPECT_NE(std::find(fanResult.indices.begin(), fanResult.indices.end(), 0u), fanResult.indices.end()) << "固定した端点が三角形ごと消えた";
}

namespace
{
	// 位置・法線・UV だけを指定した頂点(接線は法線に直交する適当な単位ベクトル。テスト用)。
	[[nodiscard]] StaticMeshVertex MakeHoppeTestVertex(const float x, const float y, const float z, const float nx, const float ny, const float nz,
		const float u, const float v)
	{
		StaticMeshVertex vertex{};
		vertex.position[0] = x;
		vertex.position[1] = y;
		vertex.position[2] = z;
		vertex.normal[0] = nx;
		vertex.normal[1] = ny;
		vertex.normal[2] = nz;
		vertex.uv[0] = u;
		vertex.uv[1] = v;
		// 法線に直交する接線: 法線が z 寄りなら x 軸、そうでなければ z 軸との外積。
		const float ax{ std::fabs(nz) > 0.5f ? 1.0f : 0.0f }, az{ std::fabs(nz) > 0.5f ? 0.0f : 1.0f };
		const float tx{ ny * az }, ty{ nz * ax - nx * az }, tz{ -ny * ax };
		const float tl{ std::sqrt(tx * tx + ty * ty + tz * tz) };
		vertex.tangent[0] = tx / tl;
		vertex.tangent[1] = ty / tl;
		vertex.tangent[2] = tz / tl;
		vertex.tangent[3] = 1.0f;
		return vertex;
	}
}

// 部品を消した後に幽霊の縮約が起きない(§97): 三角両錘(5 頂点・6 枚。赤道の辺はリンク条件に反する = 部品ごと消す経路)と、全頂点を固定した
// 離れた四角形(縮約できない = キューが空になるまで回る)を、届かない目標まで簡約する。部品を消した後は、消えた部品の頂点は三角形を持たないので
// それ以上の縮約は無く、誤差は部品の半径(面の頂点の重心から最も遠い頂点 = 赤道の 1.0)のまま。直す前は、消えた部品の頂点に古い候補が残り、
// 三角形を 1 枚も持たない頂点同士の「縮約」が二次形式の値(ここでは法線の差の項を大きくしてある)を誤差に積んでいた。
TEST(MeshletCookTest, HoppeComponentRemovalLeavesNoGhostCollapses)
{
	RenderMeshData mesh{};
	const float h{ 0.1f };
	const float c120{ -0.5f }, s120{ 0.8660254f };
	// 赤道の法線は 20° ずつ(赤道の辺の属性の費用を小さく)、頂点の法線は ±z(頂点の辺の費用を大きく = 赤道の辺が先に選ばれる)。
	mesh.vertices.push_back(MakeHoppeTestVertex(1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f));
	mesh.vertices.push_back(MakeHoppeTestVertex(c120, s120, 0.0f, 0.9396926f, 0.3420201f, 0.0f, 0.0f, 0.0f));
	mesh.vertices.push_back(MakeHoppeTestVertex(c120, -s120, 0.0f, 0.7660444f, 0.6427876f, 0.0f, 0.0f, 0.0f));
	mesh.vertices.push_back(MakeHoppeTestVertex(0.0f, 0.0f, h, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f));
	mesh.vertices.push_back(MakeHoppeTestVertex(0.0f, 0.0f, -h, 0.0f, 0.0f, -1.0f, 0.0f, 0.0f));
	mesh.indices = { 0, 1, 3, 1, 2, 3, 2, 0, 3, 1, 0, 4, 2, 1, 4, 0, 2, 4 };
	// 離れた四角形(全頂点を固定)。
	const uint32_t quad0{ static_cast<uint32_t>(mesh.vertices.size()) };
	for (const auto& c : { std::array<float, 2>{ 10.0f, 0.0f }, std::array<float, 2>{ 11.0f, 0.0f }, std::array<float, 2>{ 11.0f, 1.0f },
			 std::array<float, 2>{ 10.0f, 1.0f } })
	{
		mesh.vertices.push_back(MakeHoppeTestVertex(c[0], c[1], 0.0f, 0.0f, 0.0f, 1.0f, c[0] - 10.0f, c[1]));
	}
	mesh.indices.insert(mesh.indices.end(), { quad0, quad0 + 1, quad0 + 2, quad0, quad0 + 2, quad0 + 3 });
	std::vector<uint32_t> remap{ ExactPositionRemap(mesh) };
	std::vector<unsigned char> lock(mesh.vertices.size(), 0);
	for (uint32_t v = quad0; v < mesh.vertices.size(); ++v)
	{
		lock[v] = meshopt_SimplifyVertex_Lock;
	}
	HoppeSimplifySettings settings{};
	settings.normalScale = 10.0f;
	const HoppeSimplifyResult result{ SimplifyHoppe(mesh, remap, lock, mesh.indices, settings, 3) };
	ASSERT_EQ(result.indices.size(), 6u) << "両錘が消えて四角形だけが残るはず";
	for (const uint32_t v : result.indices)
	{
		EXPECT_GE(v, quad0) << "両錘の頂点が出力に残った";
	}
	std::printf("[hoppe] ghost: error %.4f shape %.4f attribute %.4f part %.4f\n", static_cast<double>(result.error),
		static_cast<double>(result.shapeError), static_cast<double>(result.attributeError), static_cast<double>(result.partRemovalError));
	EXPECT_NEAR(result.partRemovalError, 1.0f, 1e-3f) << "部品の半径";
	EXPECT_LE(result.error, 1.0f + 1e-3f) << "部品を消した後の縮約が誤差を膨らませた(消えた部品の頂点に古い候補が残っている)";
	EXPECT_LE(result.attributeError, 1e-3f) << "部品の削除に属性の誤差は無い";
}

// 固定(Lock)した位置の複製(ウェッジ)は 1 つにまとめない(§97): 開いた縁の上の位置 A に UV の違う 2 つの固定の頂点(w1 = 左の島・w2 = 右の島)があり、
// 隣の自由な頂点 B は 1 つのウェッジで両方の島の三角形に乗る(継ぎ目の不連続が B で消えている)。B を A へ潰すと、消える 2 枚が w1 と w2 の両方を B と
// 結ぶので、Hoppe 1999 §5 の規則では w1・w2・B が 1 組になる。直す前はその組を w1 に束ねて w2 を出力から消し、右の島の三角形(A, R, S)が左の島の
// UV を持っていた(= 隣のグループが参照する固定の頂点の属性が変わる)。直した後は固定のウェッジ同士をまとめず、w2 は右の島の三角形に残る。
TEST(MeshletCookTest, HoppeKeepsEachLockedWedgeAtSharedBorder)
{
	RenderMeshData mesh{};
	mesh.vertices.push_back(MakeHoppeTestVertex(0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f));   // 0: A w1(左の島)
	mesh.vertices.push_back(MakeHoppeTestVertex(0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f));   // 1: A w2(右の島)
	mesh.vertices.push_back(MakeHoppeTestVertex(-1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, -1.0f, 0.0f)); // 2: L
	mesh.vertices.push_back(MakeHoppeTestVertex(0.0f, 0.0f, 0.2f, 0.0f, 1.0f, 0.0f, 0.5f, 0.2f));   // 3: B(自由)
	mesh.vertices.push_back(MakeHoppeTestVertex(1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 2.0f, 0.0f));   // 4: R
	mesh.vertices.push_back(MakeHoppeTestVertex(0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 0.5f, 1.0f));   // 5: T
	mesh.vertices.push_back(MakeHoppeTestVertex(1.0f, 0.0f, -0.5f, 0.0f, 1.0f, 0.0f, 2.0f, -0.5f)); // 6: S
	mesh.indices = { 0, 2, 3, 1, 3, 4, 2, 5, 3, 3, 5, 4, 1, 4, 6 };
	std::vector<uint32_t> remap{ ExactPositionRemap(mesh) };
	std::vector<unsigned char> lock(mesh.vertices.size(), meshopt_SimplifyVertex_Lock);
	lock[3] = 0;
	HoppeSimplifySettings flat{};
	flat.normalScale = 0.0f;
	flat.uvScale = 0.0f;
	flat.uv1Scale = 0.0f;
	flat.colorScale = 0.0f;
	flat.boundaryWeight = 0.0f;
	flat.seamWeight = 0.0f;
	const HoppeSimplifyResult result{ SimplifyHoppe(mesh, remap, lock, mesh.indices, flat, 9) };
	ASSERT_EQ(result.indices.size(), 9u) << "B だけが潰れて 3 枚になるはず";
	const auto count = [&](const uint32_t v) { return std::count(result.indices.begin(), result.indices.end(), v); };
	EXPECT_EQ(count(3), 0) << "B が残った";
	EXPECT_GT(count(0), 0) << "左の島の固定の頂点 w1 が出力から消えた";
	EXPECT_GT(count(1), 0) << "右の島の固定の頂点 w2 が出力から消えた(固定のウェッジ同士が 1 つに束ねられた)";
	for (size_t t = 0; t + 2 < result.indices.size(); t += 3)
	{
		const std::array<uint32_t, 3> tri{ result.indices[t], result.indices[t + 1], result.indices[t + 2] };
		for (const uint32_t v : tri)
		{
			ASSERT_LT(v, mesh.vertices.size());
			EXPECT_TRUE(v < 7u) << "固定だけのメッシュで頂点が足された";
		}
		const bool hasR{ std::find(tri.begin(), tri.end(), 4u) != tri.end() }, hasS{ std::find(tri.begin(), tri.end(), 6u) != tri.end() };
		if (hasR && hasS)
		{
			EXPECT_NE(std::find(tri.begin(), tri.end(), 1u), tri.end()) << "右の島の三角形 (A, R, S) の A が右の島のウェッジ w2 でない";
		}
	}
}

// Protect(meshopt_SimplifyVertex_Protect)を Hoppe でも守る(§97): 継ぎ目(x = 8 の列。左右で UV が違う複製)の頂点に Protect を立てると、
// その頂点は継ぎ目に沿った辺でだけ端点へ潰れる(最適な位置も使わない。開いた縁と重なる端は動かない)= 出力の継ぎ目の頂点は元の格子点に留まり、
// 継ぎ目をまたぐ三角形はできない。Protect 無しでは継ぎ目の頂点も最適な位置へ動く(前提の確認)。
TEST(MeshletCookTest, HoppeProtectKeepsSeamVerticesOnSeam)
{
	const uint32_t cells{ 16 };
	const float seamX{ static_cast<float>(cells / 2) };
	const auto audit = [&](const bool protect, uint32_t& outOffSeam, uint32_t& outStraddling, uint32_t& outOffLattice)
	{
		RenderMeshData mesh{ MakeSeamGridMesh(cells, 1.5f) };
		std::vector<uint32_t> remap{ ExactPositionRemap(mesh) };
		std::vector<unsigned char> lock(mesh.vertices.size(), 0);
		if (protect)
		{
			for (size_t v = 0; v < mesh.vertices.size(); ++v)
			{
				if (mesh.vertices[v].position[0] == seamX)
				{
					lock[v] = meshopt_SimplifyVertex_Protect;
				}
			}
		}
		const size_t sourceVertices{ mesh.vertices.size() };
		const HoppeSimplifyResult result{ SimplifyHoppe(mesh, remap, lock, mesh.indices, HoppeSimplifySettings{}, mesh.indices.size() / 4 / 3 * 3) };
		ASSERT_LT(result.indices.size(), mesh.indices.size());
		outOffSeam = outStraddling = outOffLattice = 0;
		for (size_t t = 0; t + 2 < result.indices.size(); t += 3)
		{
			bool left{ false }, right{ false };
			for (size_t c = 0; c < 3; ++c)
			{
				const uint32_t v{ result.indices[t + c] };
				ASSERT_LT(v, mesh.vertices.size());
				const StaticMeshVertex& vertex{ mesh.vertices[v] };
				left |= vertex.position[0] < seamX - 1e-4f;
				right |= vertex.position[0] > seamX + 1e-4f;
				// 継ぎ目の複製(右の島の u = 1.5。右の島の内側は u ≤ 1)から出た頂点: 継ぎ目の上(x = 8)で、z は格子点。
				if (vertex.uv[0] > 1.25f)
				{
					if (std::fabs(vertex.position[0] - seamX) > 1e-4f)
					{
						++outOffSeam;
					}
					else if (std::fabs(vertex.position[2] - std::round(vertex.position[2])) > 1e-4f)
					{
						++outOffLattice;
					}
				}
			}
			outStraddling += (left && right) ? 1u : 0u;
		}
		std::printf("[hoppe] protect=%d: %zu tris, appended %zu, seam vertices off the seam %u, off lattice %u, straddling tris %u\n", protect ? 1 : 0,
			result.indices.size() / 3, mesh.vertices.size() - sourceVertices, outOffSeam, outOffLattice, outStraddling);
	};
	uint32_t offSeam{ 0 }, straddling{ 0 }, offLattice{ 0 };
	audit(false, offSeam, straddling, offLattice);
	EXPECT_GT(offSeam + straddling + offLattice, 0u) << "前提: Protect 無しでは継ぎ目の頂点が格子点から動く";
	audit(true, offSeam, straddling, offLattice);
	EXPECT_EQ(offSeam, 0u) << "Protect の頂点が継ぎ目を離れた";
	EXPECT_EQ(offLattice, 0u) << "Protect の頂点が端点以外(最適な位置)へ動いた";
	EXPECT_EQ(straddling, 0u) << "継ぎ目をまたぐ三角形ができた";
}

// §95 の protectSeams(PS)が DAG の Hoppe(全体 DAG)にも届く(§97): 継ぎ目の格子を Hoppe で DAG にすると、PS 無しでは継ぎ目の複製から出た
// (足した)頂点が継ぎ目(x = cells / 2)を離れるものがあり、PS ありでは 1 つも離れない。出力も変わる。
TEST(MeshletCookTest, ProtectSeamsReachesHoppeDag)
{
	const uint32_t cells{ 64 };
	const float seamX{ static_cast<float>(cells / 2) };
	const auto build = [&](const bool protect, uint32_t& outOffSeam) -> RenderMeshData
	{
		RenderMeshData mesh{ MakeSeamGridMesh(cells, 1.5f) };
		const size_t sourceVertices{ mesh.vertices.size() };
		MeshletBuildOptions options{ HoppeOptions() };
		options.wholeMeshDagForHoppe = true;
		options.protectSeams = protect;
		BuildMeshlets(mesh, options);
		EXPECT_GT(mesh.vertices.size(), sourceVertices);
		outOffSeam = 0;
		for (size_t v = sourceVertices; v < mesh.vertices.size(); ++v)
		{
			const StaticMeshVertex& x{ mesh.vertices[v] };
			if (x.uv[0] > 1.25f && std::fabs(x.position[0] - seamX) > 1e-4f)
			{
				++outOffSeam;
			}
		}
		std::printf("[hoppe] dag protectSeams=%d: vertices %zu (+%zu), seam vertices off the seam %u\n", protect ? 1 : 0, mesh.vertices.size(),
			mesh.vertices.size() - sourceVertices, outOffSeam);
		return mesh;
	};
	uint32_t offSeamFree{ 0 }, offSeamProtected{ 0 };
	const RenderMeshData free{ build(false, offSeamFree) };
	const RenderMeshData protectedMesh{ build(true, offSeamProtected) };
	EXPECT_GT(offSeamFree, 0u) << "前提: PS 無しでは継ぎ目の頂点が動く";
	EXPECT_EQ(offSeamProtected, 0u) << "PS が DAG の Hoppe に届いていない";
	EXPECT_TRUE(free.meshletVertices != protectedMesh.meshletVertices || free.vertices.size() != protectedMesh.vertices.size()) << "PS で出力が変わらない";
}

// 計測用(§97): 実資産(Sandbox の Venice の StaticMesh)を cook ホストと同じ入力で読み、V3 / Hoppe それぞれで PS(protectSeams)の有無の出力を比べる。
// 動かし方: Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=MeshletCookTest.DISABLED_ProtectSeamsOnRealAssets
TEST(MeshletCookTest, DISABLED_ProtectSeamsOnRealAssets)
{
	const std::filesystem::path cooked{ zen::test::FindSandboxCookedDir() };
	if (cooked.empty())
	{
		GTEST_SKIP() << "cook 済み Sandbox が無い";
	}
	const std::filesystem::path scene{ cooked.parent_path().parent_path() / L"Assets" / L"VeniceAll" / L"scene" };
	for (const wchar_t* const name : { L"sm_Elevation_02_05_Shutters_01_L12.znasset", L"sm_AdPillar_01_01.znasset", L"sm_Roof_01_426.znasset" })
	{
		RenderMeshData source{};
		const std::u8string path{ (scene / name).u8string() };
		if (!ReadImportedMeshGeometryFromAsset(path.c_str(), source) || source.vertices.empty())
		{
			std::printf("[protect] %ls: 読めない\n", name);
			continue;
		}
		RecomputeTangentsMikkTSpace(source);
		std::vector<uint32_t> remap(source.vertices.size());
		meshopt_generatePositionRemap(remap.data(), &source.vertices[0].position[0], source.vertices.size(), sizeof(StaticMeshVertex));
		uint32_t seamPositions{ 0 };
		for (uint32_t v = 0; v < source.vertices.size(); ++v)
		{
			const uint32_t c{ remap[v] };
			seamPositions += (c != v && (source.vertices[v].uv[0] != source.vertices[c].uv[0] || source.vertices[v].uv[1] != source.vertices[c].uv[1])) ? 1u : 0u;
		}
		std::printf("[protect] %ls: vertices %zu tris %zu submeshes %zu seam duplicates %u\n", name, source.vertices.size(), source.indices.size() / 3,
			source.subMeshes.size(), seamPositions);
		for (const uint32_t mode : { 0u, 1u, 2u, 3u })
		{
			const bool hoppe{ (mode & 1u) != 0 };
			const bool withDiagnostics{ (mode & 2u) != 0 }; // 診断の有無で出力が変わらないことも見る(cook ホストは診断なし)
			std::vector<RenderMeshData> out{};
			for (const bool protect : { false, true })
			{
				RenderMeshData mesh{ source };
				MeshletBuildOptions options{};
				options.colorAttributeWeight = 0.5f;
				if (hoppe)
				{
					options.simplifier = MeshletSimplifier::Hoppe;
					options.wholeMeshDagForHoppe = true;
				}
				options.protectSeams = protect;
				MeshletBuildDiagnostics diagnostics{};
				options.diagnostics = withDiagnostics ? &diagnostics : nullptr;
				BuildMeshlets(mesh, options);
				uint64_t seams{ 0 }, locked{ 0 }, groups{ 0 };
				for (const MeshletBuildLevelDiagnostics& level : diagnostics.levels)
				{
					seams += level.seamPositions;
					locked += level.lockedGroupBorder;
					groups += level.groupsVertexUpdated;
				}
				std::printf("[protect]   %s diag=%d PS=%d: meshlets %zu vertices %zu (+%zu) diag seam positions %" PRIu64 " locked borders %" PRIu64 " hoppe groups %" PRIu64 "\n",
					hoppe ? "Hoppe" : "V3", withDiagnostics ? 1 : 0, protect ? 1 : 0, mesh.meshlets.size(), mesh.vertices.size(), mesh.vertices.size() - source.vertices.size(),
					seams, locked, groups);
				out.push_back(std::move(mesh));
			}
			const bool same{ out[0].meshletVertices == out[1].meshletVertices && out[0].vertices.size() == out[1].vertices.size() };
			std::printf("[protect]   %s: PS で出力が%s\n", hoppe ? "Hoppe" : "V3", same ? "変わらない" : "変わる");
		}
	}
}

// 計測用(§97.4): 実資産を既定 / Hoppe で DAG にし、クラスタが参照する頂点を「fp32 のまま一意」と「GPU の 16 B パック(位置の格子・oct16 法線・
// half UV・接線 16 bit)に量子化した後で一意」で数える。差 = 量子化すれば 1 つに溶接できるのに別の頂点として持っている数(Hoppe が角ごとに解き直した
// 属性のわずかな差で割れた頂点)。動かし方: --gtest_also_run_disabled_tests --gtest_filter=MeshletCookTest.DISABLED_VertexDuplicatesAfterQuantization
TEST(MeshletCookTest, DISABLED_VertexDuplicatesAfterQuantization)
{
	const std::filesystem::path cooked{ zen::test::FindSandboxCookedDir() };
	if (cooked.empty())
	{
		GTEST_SKIP() << "cook 済み Sandbox が無い";
	}
	const std::filesystem::path scene{ cooked.parent_path().parent_path() / L"Assets" / L"VeniceAll" / L"scene" };
	for (const wchar_t* const name : { L"sm_Elevation_02_05_Shutters_01_L12.znasset", L"sm_AdPillar_01_01.znasset", L"sm_Roof_01_426.znasset",
			 L"sm_Elevation_07_01_Wall_13.znasset" })
	{
		RenderMeshData source{};
		const std::u8string path{ (scene / name).u8string() };
		if (!ReadImportedMeshGeometryFromAsset(path.c_str(), source) || source.vertices.empty())
		{
			std::printf("[quant] %ls: 読めない\n", name);
			continue;
		}
		RecomputeTangentsMikkTSpace(source);
		for (const bool hoppe : { false, true })
		{
			RenderMeshData mesh{ source };
			MeshletBuildOptions options{};
			options.colorAttributeWeight = 0.5f;
			if (hoppe)
			{
				options.simplifier = MeshletSimplifier::Hoppe;
				options.wholeMeshDagForHoppe = true;
			}
			BuildMeshlets(mesh, options);
			float boundsMin[3]{ FLT_MAX, FLT_MAX, FLT_MAX }, boundsMax[3]{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
			for (const StaticMeshVertex& v : mesh.vertices)
			{
				for (uint32_t i = 0; i < 3; ++i)
				{
					boundsMin[i] = std::min(boundsMin[i], v.position[i]);
					boundsMax[i] = std::max(boundsMax[i], v.position[i]);
				}
			}
			const MeshVertexQuantization quant{ ComputeMeshVertexQuantization(boundsMin, boundsMax) };
			// クラスタが参照する頂点(一意)。段ごとではなくメッシュ全体(メッシュの頂点バッファ = 全段の和)。
			std::vector<unsigned char> referenced(mesh.vertices.size(), 0);
			for (const uint32_t v : mesh.meshletVertices)
			{
				referenced[v] = 1;
			}
			std::set<std::string> rawKeys{}, packedKeys{}, packedAppended{};
			size_t referencedCount{ 0 }, appendedCount{ 0 };
			for (uint32_t v = 0; v < mesh.vertices.size(); ++v)
			{
				if (referenced[v] == 0)
				{
					continue;
				}
				++referencedCount;
				rawKeys.insert(std::string{ reinterpret_cast<const char*>(&mesh.vertices[v]), sizeof(StaticMeshVertex) });
				std::byte packed[kPackedMeshVertexStride]{};
				PackMeshVertex(mesh.vertices[v], quant, packed);
				const std::string key{ reinterpret_cast<const char*>(packed), sizeof(packed) };
				packedKeys.insert(key);
				if (v >= source.vertices.size())
				{
					++appendedCount;
					packedAppended.insert(key);
				}
			}
			std::printf("[quant] %ls %s: referenced %zu (appended %zu) | unique fp32 %zu | unique packed16 %zu (-%.1f%%) | appended unique packed %zu\n", name,
				hoppe ? "Hoppe" : "V3   ", referencedCount, appendedCount, rawKeys.size(), packedKeys.size(),
				100.0 * static_cast<double>(rawKeys.size() - packedKeys.size()) / static_cast<double>(std::max<size_t>(rawKeys.size(), 1)), packedAppended.size());
		}
	}
}

// §98 の取り直し Geometric(印 RN): 段 1 以上の法線を「粗い面の面法線の面積重み付き平均」から作る(元の面を見ない)。
// (a) 起伏のある格子・溶接 179°・次の段へ渡さない設定: 足した頂点の法線 = その頂点を使う発行三角形の面法線の面積重み付き和の単位ベクトル
//     (次の段へ渡さないので、足した頂点を使う三角形は作った段のものだけ = 厳密に比べられる)。元の面から取る Fit では成り立たない(落ちることを確認)。
// (b) 硬い辺の立方体・溶接 45°: 発行三角形のどの角も自分の面の法線(90° の隣の面と溶接しない・元の硬い辺を保つ)。
// どちらも LOD0 は変えず、グループの外周は水密、足した頂点の接線は法線に直交する単位長。
TEST(MeshletCookTest, GeometricResolveBuildsNormalsFromCoarseFaces)
{
	// (a)
	{
		const RenderMeshData source{ MakeShadedGridMesh(64, 1.5f, false) };
		const auto build = [&](const MeshletAttributeResolve mode)
		{
			RenderMeshData mesh{ source };
			MeshletBuildOptions options{ ResolveOptions(mode) };
			options.attributeResolveWeldDegrees = 179.0f;
			options.attributeResolveFeedback = false;
			BuildMeshlets(mesh, options);
			return mesh;
		};
		const auto audit = [&](const RenderMeshData& mesh, uint32_t& outAppended, uint32_t& outMismatched)
		{
			std::vector<std::array<double, 3>> sum(mesh.vertices.size(), { 0.0, 0.0, 0.0 });
			ForEachGeneratedTriangle(mesh, [&](const std::array<uint32_t, 3>& t)
			{
				const float* const a{ mesh.vertices[t[0]].position };
				const float* const b{ mesh.vertices[t[1]].position };
				const float* const c{ mesh.vertices[t[2]].position };
				const double u[3]{ static_cast<double>(b[0]) - a[0], static_cast<double>(b[1]) - a[1], static_cast<double>(b[2]) - a[2] };
				const double w[3]{ static_cast<double>(c[0]) - a[0], static_cast<double>(c[1]) - a[1], static_cast<double>(c[2]) - a[2] };
				const double n[3]{ u[1] * w[2] - u[2] * w[1], u[2] * w[0] - u[0] * w[2], u[0] * w[1] - u[1] * w[0] }; // 長さ = 面積 × 2
				for (const uint32_t v : t)
				{
					for (uint32_t k = 0; k < 3; ++k)
					{
						sum[v][k] += n[k];
					}
				}
			});
			outAppended = outMismatched = 0;
			for (size_t v = source.vertices.size(); v < mesh.vertices.size(); ++v)
			{
				++outAppended;
				const double l{ std::sqrt(sum[v][0] * sum[v][0] + sum[v][1] * sum[v][1] + sum[v][2] * sum[v][2]) };
				ASSERT_GT(l, 0.0) << "足した頂点 " << v << " をどの発行三角形も使わない";
				const StaticMeshVertex& vertex{ mesh.vertices[v] };
				const double dot{ (sum[v][0] * vertex.normal[0] + sum[v][1] * vertex.normal[1] + sum[v][2] * vertex.normal[2]) / l };
				outMismatched += dot < 0.9999 ? 1u : 0u;
				const float tl{ std::sqrt(vertex.tangent[0] * vertex.tangent[0] + vertex.tangent[1] * vertex.tangent[1] + vertex.tangent[2] * vertex.tangent[2]) };
				EXPECT_NEAR(tl, 1.0f, 1.0e-4f) << "頂点 " << v;
				EXPECT_NEAR(vertex.tangent[0] * vertex.normal[0] + vertex.tangent[1] * vertex.normal[1] + vertex.tangent[2] * vertex.normal[2], 0.0f, 1.0e-4f) << "頂点 " << v;
			}
		};
		const RenderMeshData geometric{ build(MeshletAttributeResolve::Geometric) };
		EXPECT_EQ(geometric.indices, source.indices) << "LOD0 が変わった";
		EXPECT_EQ(CountDagGroupsWithBoundaryMismatch(geometric), 0u) << "グループの外周が変わった(ひび割れ)";
		uint32_t appended{ 0 }, mismatched{ 0 };
		audit(geometric, appended, mismatched);
		std::printf("[rn] grid: appended %u, normals not equal to the coarse face average %u\n", appended, mismatched);
		EXPECT_GT(appended, 0u) << "Geometric が頂点を足していない";
		EXPECT_EQ(mismatched, 0u) << "足した頂点の法線が粗い面の面法線の平均と違う";
		const RenderMeshData fit{ build(MeshletAttributeResolve::Fit) };
		uint32_t fitAppended{ 0 }, fitMismatched{ 0 };
		audit(fit, fitAppended, fitMismatched);
		std::printf("[rn] grid Fit: appended %u, normals not equal to the coarse face average %u\n", fitAppended, fitMismatched);
		EXPECT_GT(fitMismatched, 0u) << "前提: 元の面から取る Fit は粗い面の平均と一致しない(検査が Geometric を見分けていない)";
	}
	// (b)
	{
		const RenderMeshData source{ MakeHardEdgedCube(24) };
		// 面の上の三角形(面法線が軸)の角だけ見る。Permissive の簡約が硬い辺をまたいで作る三角形(面法線が斜め)は角の法線がどれかの面の法線に
		// なるしかないので対象外。面の上の三角形が隣の面の頂点(法線が 90° 違う)を参照する角は、Lock(グループ境界)でなければ取り直しで自分の面の法線になる。
		const auto measure = [&](const MeshletAttributeResolve mode, uint32_t& outCorners, uint32_t& outMisaligned)
		{
			RenderMeshData mesh{ source };
			MeshletBuildOptions options{ ResolveOptions(mode) };
			options.attributeResolveWeldDegrees = 45.0f;
			BuildMeshlets(mesh, options);
			ASSERT_FALSE(mesh.dagGroups.empty());
			outCorners = outMisaligned = 0;
			uint32_t straddling{ 0 };
			ForEachGeneratedTriangle(mesh, [&](const std::array<uint32_t, 3>& t)
			{
				const std::array<float, 3> n{ FaceNormalOf(mesh, t) };
				if (std::max(std::max(std::fabs(n[0]), std::fabs(n[1])), std::fabs(n[2])) < 0.999f)
				{
					++straddling;
					return;
				}
				for (const uint32_t v : t)
				{
					++outCorners;
					outMisaligned += NormalDot(mesh, v, n) < 0.999f ? 1u : 0u;
				}
			});
			std::printf("[rn] cube %s: corners on flat faces %u, not aligned with own face %u, straddling triangles %u, appended %zu\n",
				mode == MeshletAttributeResolve::Geometric ? "Geometric" : "Off", outCorners, outMisaligned, straddling, mesh.vertices.size() - source.vertices.size());
		};
		uint32_t cornersGeometric{ 0 }, misalignedGeometric{ 0 }, cornersOff{ 0 }, misalignedOff{ 0 };
		measure(MeshletAttributeResolve::Geometric, cornersGeometric, misalignedGeometric);
		measure(MeshletAttributeResolve::Off, cornersOff, misalignedOff);
		EXPECT_GT(cornersGeometric, 0u);
		EXPECT_LE(misalignedGeometric, misalignedOff) << "取り直しで面の上の角が自分の面の法線から外れた(90° の隣の面と溶接した)";
	}
}

// 計測用(§98 の ①): 実資産(Sandbox の Venice の StaticMesh 全部)の「開いた縁」の位置のうち、別の位置が 0.1 mm / 1 mm 以内にあるもの(溶接で閉じる候補)と、
// 自分が端点でない開いた辺の上に 1 mm 以内で乗るもの(T 字接合の候補)を数える。Simplygon は簡約の前に溶接・T 字除去を必ず行う(公開文書)。
// Zen は位置が完全一致の頂点だけ同一視するので、こうした縁は簡約を縛る(縁に沿ってしか動けない)まま粗い段まで残る(§93 の開いた縁 2% → 13%)。
// 動かし方: --gtest_also_run_disabled_tests --gtest_filter=MeshletCookTest.DISABLED_OpenBorderWeldCandidatesOnRealAssets
TEST(MeshletCookTest, DISABLED_OpenBorderWeldCandidatesOnRealAssets)
{
	const std::filesystem::path cooked{ zen::test::FindSandboxCookedDir() };
	if (cooked.empty())
	{
		GTEST_SKIP() << "cook 済み Sandbox が無い";
	}
	const std::filesystem::path scene{ cooked.parent_path().parent_path() / L"Assets" / L"VeniceAll" / L"scene" };
	struct Row final
	{
		std::string name{};
		size_t positions{ 0 }, triangles{ 0 }, openEdges{ 0 }, nonManifoldEdges{ 0 }, openPositions{ 0 }, weld01{ 0 }, weld1{ 0 }, tjunction1{ 0 }, residual{ 0 };
		bool tjunctionSkipped{ false };
	};
	std::vector<Row> rows{};
	std::vector<std::filesystem::path> files{};
	for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator{ scene })
	{
		const std::wstring file{ entry.path().filename().wstring() };
		if (entry.is_regular_file() && file.rfind(L"sm_", 0) == 0 && entry.path().extension() == L".znasset")
		{
			files.push_back(entry.path());
		}
	}
	std::sort(files.begin(), files.end());
	constexpr double kEps01{ 1.0e-4 }; // 0.1 mm(資産の単位 = m)
	constexpr double kEps1{ 1.0e-3 };  // 1 mm
	for (const std::filesystem::path& file : files)
	{
		RenderMeshData source{};
		const std::u8string path{ file.u8string() };
		if (!ReadImportedMeshGeometryFromAsset(path.c_str(), source) || source.vertices.empty() || source.indices.size() < 3)
		{
			continue;
		}
		Row row{};
		row.name = file.filename().string();
		row.triangles = source.indices.size() / 3;
		std::vector<uint32_t> remap(source.vertices.size());
		meshopt_generatePositionRemap(remap.data(), &source.vertices[0].position[0], source.vertices.size(), sizeof(StaticMeshVertex));
		std::set<uint32_t> canonical{ remap.begin(), remap.end() };
		row.positions = canonical.size();
		std::map<uint64_t, uint32_t> edgeUse{};
		for (size_t t = 0; t + 2 < source.indices.size(); t += 3)
		{
			for (uint32_t k = 0; k < 3; ++k)
			{
				const uint32_t a{ remap[source.indices[t + k]] }, b{ remap[source.indices[t + (k + 1) % 3]] };
				if (a != b)
				{
					++edgeUse[(static_cast<uint64_t>(std::min(a, b)) << 32) | std::max(a, b)];
				}
			}
		}
		std::vector<std::pair<uint32_t, uint32_t>> openEdges{};
		std::set<uint32_t> openSet{};
		for (const auto& [key, uses] : edgeUse)
		{
			if (uses == 1)
			{
				const uint32_t a{ static_cast<uint32_t>(key >> 32) }, b{ static_cast<uint32_t>(key & 0xFFFFFFFFu) };
				openEdges.emplace_back(a, b);
				openSet.insert(a);
				openSet.insert(b);
			}
			else if (uses > 2)
			{
				++row.nonManifoldEdges;
			}
		}
		row.openEdges = openEdges.size();
		row.openPositions = openSet.size();
		if (openSet.empty())
		{
			rows.push_back(row);
			continue;
		}
		// 位置の格子(セル = 1 mm)。全ての位置の代表を入れ、開いた縁の位置ごとに 27 セルの中の最近の別の位置を探す。
		const auto cellOf = [&](const float* p, const double cell)
		{
			return std::array<int64_t, 3>{ static_cast<int64_t>(std::floor(p[0] / cell)), static_cast<int64_t>(std::floor(p[1] / cell)), static_cast<int64_t>(std::floor(p[2] / cell)) };
		};
		std::map<std::array<int64_t, 3>, std::vector<uint32_t>> grid{};
		for (const uint32_t c : canonical)
		{
			grid[cellOf(source.vertices[c].position, kEps1)].push_back(c);
		}
		const auto distance2 = [&](const float* p, const float* q)
		{
			const double d[3]{ static_cast<double>(p[0]) - q[0], static_cast<double>(p[1]) - q[1], static_cast<double>(p[2]) - q[2] };
			return d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
		};
		std::vector<uint32_t> notWeldable{};
		for (const uint32_t c : openSet)
		{
			const float* const p{ source.vertices[c].position };
			const std::array<int64_t, 3> cell{ cellOf(p, kEps1) };
			double best{ DBL_MAX };
			for (int64_t dz = -1; dz <= 1; ++dz)
			{
				for (int64_t dy = -1; dy <= 1; ++dy)
				{
					for (int64_t dx = -1; dx <= 1; ++dx)
					{
						const auto it{ grid.find({ cell[0] + dx, cell[1] + dy, cell[2] + dz }) };
						if (it == grid.end())
						{
							continue;
						}
						for (const uint32_t other : it->second)
						{
							if (other != c)
							{
								best = std::min(best, distance2(p, source.vertices[other].position));
							}
						}
					}
				}
			}
			if (best <= kEps01 * kEps01)
			{
				++row.weld01;
				++row.weld1;
			}
			else if (best <= kEps1 * kEps1)
			{
				++row.weld1;
			}
			else
			{
				notWeldable.push_back(c);
			}
		}
		// T 字: 溶接できない開いた縁の位置が、自分を端点としない開いた辺の内側(端点から 1 mm より離れた所)に 1 mm 以内で乗る。
		if (static_cast<double>(notWeldable.size()) * static_cast<double>(openEdges.size()) > 4.0e8)
		{
			row.tjunctionSkipped = true;
			row.residual = notWeldable.size();
		}
		else
		{
			for (const uint32_t c : notWeldable)
			{
				const float* const p{ source.vertices[c].position };
				bool onEdge{ false };
				for (const auto& [a, b] : openEdges)
				{
					if (a == c || b == c)
					{
						continue;
					}
					const float* const pa{ source.vertices[a].position };
					const float* const pb{ source.vertices[b].position };
					const double ab[3]{ static_cast<double>(pb[0]) - pa[0], static_cast<double>(pb[1]) - pa[1], static_cast<double>(pb[2]) - pa[2] };
					const double ap[3]{ static_cast<double>(p[0]) - pa[0], static_cast<double>(p[1]) - pa[1], static_cast<double>(p[2]) - pa[2] };
					const double abLength2{ ab[0] * ab[0] + ab[1] * ab[1] + ab[2] * ab[2] };
					if (!(abLength2 > 0.0))
					{
						continue;
					}
					const double s{ (ap[0] * ab[0] + ap[1] * ab[1] + ap[2] * ab[2]) / abLength2 };
					const double abLength{ std::sqrt(abLength2) };
					if (s * abLength < kEps1 || (1.0 - s) * abLength < kEps1)
					{
						continue; // 端点のそば = 溶接の候補として既に見た
					}
					const double d[3]{ ap[0] - s * ab[0], ap[1] - s * ab[1], ap[2] - s * ab[2] };
					if (d[0] * d[0] + d[1] * d[1] + d[2] * d[2] <= kEps1 * kEps1)
					{
						onEdge = true;
						break;
					}
				}
				row.tjunction1 += onEdge ? 1u : 0u;
				row.residual += onEdge ? 0u : 1u;
			}
		}
		rows.push_back(row);
	}
	ASSERT_FALSE(rows.empty()) << "読めた資産が無い: " << scene.string();
	Row total{};
	for (const Row& r : rows)
	{
		total.positions += r.positions;
		total.triangles += r.triangles;
		total.openEdges += r.openEdges;
		total.nonManifoldEdges += r.nonManifoldEdges;
		total.openPositions += r.openPositions;
		total.weld01 += r.weld01;
		total.weld1 += r.weld1;
		total.tjunction1 += r.tjunction1;
		total.residual += r.residual;
		total.tjunctionSkipped = total.tjunctionSkipped || r.tjunctionSkipped;
	}
	const auto print = [](const char* const label, const Row& r)
	{
		std::printf("[openborder] %-48s positions %8zu tris %8zu | open edges %7zu (non-manifold %6zu) open positions %7zu = %5.1f%% | weld<=0.1mm %6zu (%5.1f%%) weld<=1mm %6zu (%5.1f%%) T<=1mm %6zu (%5.1f%%) residual %6zu (%5.1f%%)%s\n",
			label, r.positions, r.triangles, r.openEdges, r.nonManifoldEdges, r.openPositions,
			100.0 * static_cast<double>(r.openPositions) / static_cast<double>(std::max<size_t>(r.positions, 1)),
			r.weld01, 100.0 * static_cast<double>(r.weld01) / static_cast<double>(std::max<size_t>(r.openPositions, 1)),
			r.weld1, 100.0 * static_cast<double>(r.weld1) / static_cast<double>(std::max<size_t>(r.openPositions, 1)),
			r.tjunction1, 100.0 * static_cast<double>(r.tjunction1) / static_cast<double>(std::max<size_t>(r.openPositions, 1)),
			r.residual, 100.0 * static_cast<double>(r.residual) / static_cast<double>(std::max<size_t>(r.openPositions, 1)),
			r.tjunctionSkipped ? " (T 字の検査を省略した資産あり)" : "");
	};
	std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.openPositions > b.openPositions; });
	size_t withOpen{ 0 };
	for (const Row& r : rows)
	{
		withOpen += r.openPositions != 0 ? 1u : 0u;
	}
	std::printf("[openborder] %zu meshes, %zu with open borders\n", rows.size(), withOpen);
	for (size_t i = 0; i < std::min<size_t>(rows.size(), 25); ++i)
	{
		print(rows[i].name.c_str(), rows[i]);
	}
	print("TOTAL", total);
}

// 計測用(§98.4): 実資産の LOD0 で、頂点に入っている法線と「その頂点(index)を使う三角形の面法線の面積重み付き平均」との角度の分布。
// 元の法線が幾何から作れるもの(角度 ≈ 0)なら粗い面から作り直す RN の損は粗さの分だけ、作れないもの(重み付き法線・ベベルの法線など)なら RN は LOD1 から見た目を変える。
// 動かし方: --gtest_also_run_disabled_tests --gtest_filter=MeshletCookTest.DISABLED_SourceNormalsVsGeometricOnRealAssets
TEST(MeshletCookTest, DISABLED_SourceNormalsVsGeometricOnRealAssets)
{
	const std::filesystem::path cooked{ zen::test::FindSandboxCookedDir() };
	if (cooked.empty())
	{
		GTEST_SKIP() << "cook 済み Sandbox が無い";
	}
	const std::filesystem::path scene{ cooked.parent_path().parent_path() / L"Assets" / L"VeniceAll" / L"scene" };
	std::vector<std::filesystem::path> files{};
	for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator{ scene })
	{
		const std::wstring file{ entry.path().filename().wstring() };
		if (entry.is_regular_file() && file.rfind(L"sm_", 0) == 0 && entry.path().extension() == L".znasset")
		{
			files.push_back(entry.path());
		}
	}
	std::sort(files.begin(), files.end());
	std::vector<float> all{};
	size_t meshes{ 0 };
	for (const std::filesystem::path& file : files)
	{
		RenderMeshData source{};
		const std::u8string path{ file.u8string() };
		if (!ReadImportedMeshGeometryFromAsset(path.c_str(), source) || source.vertices.empty() || source.indices.size() < 3)
		{
			continue;
		}
		++meshes;
		std::vector<std::array<double, 3>> sum(source.vertices.size(), { 0.0, 0.0, 0.0 });
		for (size_t t = 0; t + 2 < source.indices.size(); t += 3)
		{
			const float* const a{ source.vertices[source.indices[t]].position };
			const float* const b{ source.vertices[source.indices[t + 1]].position };
			const float* const c{ source.vertices[source.indices[t + 2]].position };
			const double u[3]{ static_cast<double>(b[0]) - a[0], static_cast<double>(b[1]) - a[1], static_cast<double>(b[2]) - a[2] };
			const double w[3]{ static_cast<double>(c[0]) - a[0], static_cast<double>(c[1]) - a[1], static_cast<double>(c[2]) - a[2] };
			const double n[3]{ u[1] * w[2] - u[2] * w[1], u[2] * w[0] - u[0] * w[2], u[0] * w[1] - u[1] * w[0] };
			for (uint32_t k = 0; k < 3; ++k)
			{
				for (uint32_t i = 0; i < 3; ++i)
				{
					sum[source.indices[t + k]][i] += n[i];
				}
			}
		}
		std::vector<float> angles{};
		for (size_t v = 0; v < source.vertices.size(); ++v)
		{
			const double l{ std::sqrt(sum[v][0] * sum[v][0] + sum[v][1] * sum[v][1] + sum[v][2] * sum[v][2]) };
			if (!(l > 0.0))
			{
				continue;
			}
			const float* const n{ source.vertices[v].normal };
			const double dot{ std::clamp((sum[v][0] * n[0] + sum[v][1] * n[1] + sum[v][2] * n[2]) / l, -1.0, 1.0) };
			angles.push_back(Math::RadiansToDegrees(static_cast<float>(std::acos(dot))));
		}
		if (angles.empty())
		{
			continue;
		}
		std::sort(angles.begin(), angles.end());
		const auto quantile = [&](const double q) { return angles[std::min(angles.size() - 1, static_cast<size_t>(q * static_cast<double>(angles.size())))]; };
		const size_t over10{ static_cast<size_t>(angles.end() - std::lower_bound(angles.begin(), angles.end(), 10.0f)) };
		if (meshes <= 40)
		{
			std::printf("[srcnormal] %-48s vertices %7zu | median %5.1f° P90 %5.1f° P99 %5.1f° | >10° %5.1f%%\n", file.filename().string().c_str(), angles.size(),
				quantile(0.5), quantile(0.9), quantile(0.99), 100.0 * static_cast<double>(over10) / static_cast<double>(angles.size()));
		}
		all.insert(all.end(), angles.begin(), angles.end());
	}
	ASSERT_FALSE(all.empty());
	std::sort(all.begin(), all.end());
	const auto quantile = [&](const double q) { return all[std::min(all.size() - 1, static_cast<size_t>(q * static_cast<double>(all.size())))]; };
	const size_t over10{ static_cast<size_t>(all.end() - std::lower_bound(all.begin(), all.end(), 10.0f)) };
	const size_t over3{ static_cast<size_t>(all.end() - std::lower_bound(all.begin(), all.end(), 3.0f)) };
	std::printf("[srcnormal] TOTAL %zu meshes, %zu vertices | median %.2f° P75 %.2f° P90 %.2f° P99 %.2f° | >3° %.1f%% >10° %.1f%%\n", meshes, all.size(), quantile(0.5),
		quantile(0.75), quantile(0.9), quantile(0.99), 100.0 * static_cast<double>(over3) / static_cast<double>(all.size()),
		100.0 * static_cast<double>(over10) / static_cast<double>(all.size()));
}

// §102 の位置の当てはめ(PF): 球(正二十面体の 5 回分割・法線 = 位置の向き)を DAG にすると、段 1 以上の三角形は元の球の内側に張るので面が球から外れる。
// PF で固定されていない頂点を LOD0 の面へ寄せると、発行三角形の標本点から LOD0 への距離(中央値・最大)が下がり、頂点が足され、LOD0 は変わらず、
// グループの外周は水密のまま(Lock の頂点は動かさない)、足した頂点の移動は予算(1 × 段の誤差 = parentError − 子の最大 以下)の中。決定的。
TEST(MeshletCookTest, PositionFitPullsCoarseFacesOntoSourceSurface)
{
	const RenderMeshData source{ MakeIcosphere(5) };
	const auto build = [&](const bool fit, MeshletBuildDiagnostics* const diagnostics)
	{
		RenderMeshData mesh{ source };
		MeshletBuildOptions options{};
		options.positionFit = fit;
		options.diagnostics = diagnostics;
		BuildMeshlets(mesh, options);
		return mesh;
	};
	const auto generatedTriangles = [](const RenderMeshData& mesh)
	{
		std::vector<uint32_t> out{};
		ForEachGeneratedTriangle(mesh, [&](const std::array<uint32_t, 3>& t) { out.insert(out.end(), t.begin(), t.end()); });
		return out;
	};
	MeshletBuildDiagnostics diagnostics{};
	const RenderMeshData plain{ build(false, nullptr) };
	const RenderMeshData fitted{ build(true, &diagnostics) };
	ASSERT_FALSE(plain.dagGroups.empty());
	ASSERT_EQ(fitted.indices, source.indices) << "LOD0 が変わった";
	EXPECT_EQ(0, std::memcmp(fitted.vertices.data(), source.vertices.data(), source.vertices.size() * sizeof(StaticMeshVertex))) << "元の頂点が書き換わった";
	EXPECT_GT(fitted.vertices.size(), source.vertices.size()) << "頂点を足していない";
	EXPECT_EQ(CountDagGroupsWithBoundaryMismatch(fitted), 0u) << "グループの外周が変わった(ひび割れ)";
	const std::vector<uint32_t> plainTriangles{ generatedTriangles(plain) };
	const std::vector<uint32_t> fittedTriangles{ generatedTriangles(fitted) };
	ASSERT_EQ(plainTriangles.size(), fittedTriangles.size()) << "当てはめで三角形の数が変わった(接続は固定のはず)";
	const float plainMedian{ MeshletLod0SampleError(plain, plain.indices, plainTriangles, 0, 0.5f, 0.0f) };
	const float fittedMedian{ MeshletLod0SampleError(fitted, fitted.indices, fittedTriangles, 0, 0.5f, 0.0f) };
	const float plainMax{ MeshletLod0SampleError(plain, plain.indices, plainTriangles, 0, 1.0f, 0.0f) };
	const float fittedMax{ MeshletLod0SampleError(fitted, fitted.indices, fittedTriangles, 0, 1.0f, 0.0f) };
	uint64_t groups{ 0 }, moved{ 0 }, appended{ 0 };
	double before{ 0.0 }, after{ 0.0 }, maxMove{ 0.0 };
	for (const MeshletBuildLevelDiagnostics& level : diagnostics.levels)
	{
		groups += level.positionFitGroups;
		moved += level.positionFitMovedPositions;
		appended += level.positionFitAppendedVertices;
		before += level.positionFitErrorBefore;
		after += level.positionFitErrorAfter;
		maxMove = std::max(maxMove, level.positionFitMaxMove);
	}
	std::printf("[pf] sphere: LOD0 からの距離 中央値 %.5f -> %.5f, 最大 %.5f -> %.5f | groups %" PRIu64 " moved %" PRIu64 " appended %" PRIu64 " (+%zu vertices) | fit error %.3g -> %.3g, max move %.4f\n",
		static_cast<double>(plainMedian), static_cast<double>(fittedMedian), static_cast<double>(plainMax), static_cast<double>(fittedMax), groups, moved, appended,
		fitted.vertices.size() - source.vertices.size(), before, after, maxMove);
	EXPECT_GT(groups, 0u);
	EXPECT_GT(moved, 0u);
	// 中央値は細かい段(LOD0 側の標本も含む)が支配して動かないので見ない。最大(粗い段の球からの外れ)と、当てはめ自身の二乗誤差で見る。
	EXPECT_LE(fittedMedian, plainMedian * 1.05f) << "当てはめで LOD0 からの距離の中央値が増えた";
	EXPECT_LT(fittedMax, plainMax * 0.8f) << "当てはめで最大の距離が 2 割も下がらない";
	EXPECT_LT(after, before * 0.5) << "当てはめの二乗誤差が半分も減っていない";
	// 移動の予算: 段の誤差 ≤ グループの誤差(max で積む)なので、移動の最大はグループの誤差の最大を超えない。
	float maxGroupError{ 0.0f };
	for (const MeshletDagGroup& group : fitted.dagGroups)
	{
		maxGroupError = std::max(maxGroupError, group.error);
	}
	EXPECT_LE(maxMove, static_cast<double>(maxGroupError) * 1.0001 + 1.0e-6) << "移動が段の誤差の予算を超えた";
	const RenderMeshData again{ build(true, nullptr) };
	ExpectSameCookOutput(fitted, again, "位置の当てはめ");
}

// 計測用(§98.5 の ⑤): 実資産を既定で DAG にし、三角形の UV → 3D のヤコビアンの特異値の比(異方性 σ1/σ2。Sander らの stretch)と UV の退化(UV の面積 ≈ 0)を、
// LOD0 と段ごとの発行クラスタで比べる(3D の面積で重み付け)。Simplygon は TextureImportance で "UV stretch across the triangles" を費用に入れる(公開文書)が、
// Zen の属性二次誤差は頂点の UV 値の差だけを見る。段が上がるほど異方性が LOD0 より増えるなら、頂点の UV が同じでも写像が引き伸ばされる縮約を罰していない証拠。
// 動かし方: --gtest_also_run_disabled_tests --gtest_filter=MeshletCookTest.DISABLED_UvStretchByDagLevelOnRealAssets
TEST(MeshletCookTest, DISABLED_UvStretchByDagLevelOnRealAssets)
{
	const std::filesystem::path cooked{ zen::test::FindSandboxCookedDir() };
	if (cooked.empty())
	{
		GTEST_SKIP() << "cook 済み Sandbox が無い";
	}
	const std::filesystem::path scene{ cooked.parent_path().parent_path() / L"Assets" / L"VeniceAll" / L"scene" };
	std::vector<std::filesystem::path> files{};
	for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator{ scene })
	{
		const std::wstring file{ entry.path().filename().wstring() };
		// 葉・植木は除く(葉のカードは UV が絵の切り抜きで、歪みの比較に向かない)。
		if (entry.is_regular_file() && file.rfind(L"sm_", 0) == 0 && entry.path().extension() == L".znasset" && file.find(L"Tree") == std::wstring::npos
			&& file.find(L"Ivy") == std::wstring::npos && file.find(L"FlowerPot") == std::wstring::npos && file.find(L"Plant") == std::wstring::npos)
		{
			files.push_back(entry.path());
		}
	}
	std::sort(files.begin(), files.end());
	struct Bucket final
	{
		std::vector<std::pair<float, float>> samples{}; // (log2 の異方性, 3D の面積)
		double degenerateArea{ 0.0 };                  // UV が退化した三角形の 3D の面積
		double area{ 0.0 };
	};
	std::vector<Bucket> byLevel[2]{}; // [PS の有無][0 = LOD0、k = 段 k の発行クラスタ]。PS(§95 の protectSeams)で継ぎ目をまたぐ縮約を禁じたときの比較
	const auto measureTriangle = [&](const RenderMeshData& mesh, const std::array<uint32_t, 3>& t, Bucket& bucket)
	{
		const StaticMeshVertex& a{ mesh.vertices[t[0]] };
		const StaticMeshVertex& b{ mesh.vertices[t[1]] };
		const StaticMeshVertex& c{ mesh.vertices[t[2]] };
		const double e1[3]{ static_cast<double>(b.position[0]) - a.position[0], static_cast<double>(b.position[1]) - a.position[1], static_cast<double>(b.position[2]) - a.position[2] };
		const double e2[3]{ static_cast<double>(c.position[0]) - a.position[0], static_cast<double>(c.position[1]) - a.position[1], static_cast<double>(c.position[2]) - a.position[2] };
		const double n[3]{ e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] };
		const double area{ 0.5 * std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]) };
		if (!(area > 1.0e-14))
		{
			return; // 3D で退化した三角形は数えない
		}
		const double du1{ static_cast<double>(b.uv[0]) - a.uv[0] }, dv1{ static_cast<double>(b.uv[1]) - a.uv[1] };
		const double du2{ static_cast<double>(c.uv[0]) - a.uv[0] }, dv2{ static_cast<double>(c.uv[1]) - a.uv[1] };
		const double det{ du1 * dv2 - du2 * dv1 }; // UV の面積 × 2
		bucket.area += area;
		// UV の面積が 3D の面積に対して極端に小さい(密度 1e6 texel/m 相当以上)= 退化。AllowDegenerateTexCoords の対象。
		if (std::fabs(det) < 1.0e-12 * area)
		{
			bucket.degenerateArea += area;
			return;
		}
		// Su = ∂p/∂u, Sv = ∂p/∂v。計量 G = [[Su·Su, Su·Sv], [Su·Sv, Sv·Sv]] の固有値の平方根が特異値。
		double su[3]{}, sv[3]{};
		for (uint32_t k = 0; k < 3; ++k)
		{
			su[k] = (e1[k] * dv2 - e2[k] * dv1) / det;
			sv[k] = (e2[k] * du1 - e1[k] * du2) / det;
		}
		const double g11{ su[0] * su[0] + su[1] * su[1] + su[2] * su[2] };
		const double g22{ sv[0] * sv[0] + sv[1] * sv[1] + sv[2] * sv[2] };
		const double g12{ su[0] * sv[0] + su[1] * sv[1] + su[2] * sv[2] };
		const double half{ 0.5 * (g11 + g22) };
		const double disc{ std::sqrt(std::max(0.25 * (g11 - g22) * (g11 - g22) + g12 * g12, 0.0)) };
		const double lambdaMax{ half + disc }, lambdaMin{ std::max(half - disc, 1.0e-300) };
		bucket.samples.emplace_back(static_cast<float>(0.5 * std::log2(lambdaMax / lambdaMin)), static_cast<float>(area));
	};
	size_t meshes{ 0 };
	for (const std::filesystem::path& file : files)
	{
		RenderMeshData mesh{};
		const std::u8string path{ file.u8string() };
		if (!ReadImportedMeshGeometryFromAsset(path.c_str(), mesh) || mesh.vertices.empty() || mesh.indices.size() < 3 || mesh.indices.size() / 3 > 60000)
		{
			continue;
		}
		RecomputeTangentsMikkTSpace(mesh);
		const RenderMeshData source{ mesh };
		bool counted{ false };
		for (const uint32_t ps : { 0u, 1u })
		{
			std::vector<Bucket>& levels{ byLevel[ps] };
			mesh = source;
			MeshletBuildOptions options{};
			options.colorAttributeWeight = 0.5f;
			options.protectSeams = ps != 0;
			BuildMeshlets(mesh, options);
			if (mesh.dagGroups.empty())
			{
				continue;
			}
			counted = true;
			if (levels.empty())
			{
				levels.resize(1);
			}
			for (size_t t = 0; t + 2 < mesh.indices.size(); t += 3)
			{
				measureTriangle(mesh, { mesh.indices[t], mesh.indices[t + 1], mesh.indices[t + 2] }, levels[0]);
			}
			for (const MeshletDagGroup& group : mesh.dagGroups)
			{
				const size_t level{ static_cast<size_t>(group.level) + 1 };
				if (levels.size() <= level)
				{
					levels.resize(level + 1);
				}
				for (const uint32_t m : group.generated)
				{
					for (const std::array<uint32_t, 3>& t : ExpandTriangles(mesh, mesh.meshlets[m]))
					{
						measureTriangle(mesh, t, levels[level]);
					}
				}
			}
		}
		meshes += counted ? 1u : 0u;
		if (meshes >= 120)
		{
			break;
		}
	}
	ASSERT_GT(meshes, 0u) << "読めた資産が無い: " << scene.string();
	std::printf("[uvstretch] %zu meshes (<= 60k tris, leaves excluded). anisotropy = sigma1 / sigma2 of the UV->3D Jacobian, area-weighted\n", meshes);
	for (const uint32_t ps : { 0u, 1u })
	for (size_t level = 0; level < byLevel[ps].size(); ++level)
	{
		Bucket& bucket{ byLevel[ps][level] };
		if (bucket.samples.empty())
		{
			continue;
		}
		std::sort(bucket.samples.begin(), bucket.samples.end());
		double total{ 0.0 };
		for (const auto& [value, weight] : bucket.samples)
		{
			total += weight;
		}
		const auto quantile = [&](const double q)
		{
			double acc{ 0.0 };
			for (const auto& [value, weight] : bucket.samples)
			{
				acc += weight;
				if (acc >= q * total)
				{
					return std::exp2(value);
				}
			}
			return std::exp2(bucket.samples.back().first);
		};
		double over2{ 0.0 }, over4{ 0.0 };
		for (const auto& [value, weight] : bucket.samples)
		{
			over2 += value > 1.0f ? weight : 0.0;
			over4 += value > 2.0f ? weight : 0.0;
		}
		std::printf("[uvstretch] %s%s %zu: tris %8zu | anisotropy median %5.2f P90 %5.2f P99 %6.2f | area share > 2: %5.1f%% > 4: %5.1f%% | degenerate UV area %5.2f%%\n",
			ps != 0 ? "PS " : "   ", level == 0 ? "LOD0 " : "level", level, bucket.samples.size(), quantile(0.5), quantile(0.9), quantile(0.99), 100.0 * over2 / total, 100.0 * over4 / total,
			100.0 * bucket.degenerateArea / std::max(bucket.area, 1.0e-300));
	}
}

// 立方体の硬いエッジ: 面ごとに法線の違う頂点(ウェッジ)を持つ立方体を粗くしても、角(8 隅)は残り、全頂点は立方体の面の上にあり、
// どの角の法線も自分の三角形の面の法線と一致する(法線をウェッジごとに解く = 面をまたいで混ざらない)。
TEST(MeshletCookTest, HoppeKeepsCubeHardEdges)
{
	RenderMeshData mesh{ MakeHardEdgedCube(16) };
	std::vector<uint32_t> remap{ ExactPositionRemap(mesh) };
	const HoppeSimplifyResult result{ SimplifyHoppe(mesh, remap, {}, mesh.indices, HoppeSimplifySettings{}, 6 * 8 * 3) };
	ASSERT_LE(result.indices.size(), static_cast<size_t>(6 * 8 * 3)) << "目標に届かない(" << result.indices.size() / 3 << " 枚)";
	std::set<PositionKey> corners{};
	float worstDot{ 1.0f };
	float worstOffSurface{ 0.0f };
	for (size_t i = 0; i + 2 < result.indices.size(); i += 3)
	{
		const std::array<uint32_t, 3> t{ result.indices[i], result.indices[i + 1], result.indices[i + 2] };
		const std::array<float, 3> face{ FaceNormalOf(mesh, t) };
		for (const uint32_t v : t)
		{
			const float* const p{ mesh.vertices[v].position };
			worstDot = std::min(worstDot, NormalDot(mesh, v, face));
			float maxAbs{ 0.0f };
			uint32_t extremes{ 0 };
			for (uint32_t k = 0; k < 3; ++k)
			{
				maxAbs = std::max(maxAbs, std::fabs(p[k]));
				extremes += std::fabs(std::fabs(p[k]) - 1.0f) < 1.0e-4f ? 1u : 0u;
			}
			worstOffSurface = std::max(worstOffSurface, std::fabs(maxAbs - 1.0f));
			if (extremes == 3)
			{
				corners.insert(PositionOf(mesh, v));
			}
		}
	}
	std::printf("[hoppe] cube: %zu tris, corners %zu, worst normal vs own face %.2f deg, worst off-surface %.2e, relaxed %d, error %.3g (shape %.3g)\n",
		result.indices.size() / 3, corners.size(), Math::RadiansToDegrees(std::acos(std::clamp(worstDot, -1.0f, 1.0f))),
		static_cast<double>(worstOffSurface), result.relaxedTopology ? 1 : 0, static_cast<double>(result.error), static_cast<double>(result.shapeError));
	EXPECT_EQ(corners.size(), 8u) << "立方体の隅が欠けた";
	EXPECT_LT(worstOffSurface, 1.0e-4f) << "頂点が立方体の面から離れた";
	EXPECT_GT(worstDot, std::cos(Math::DegreesToRadians(1.0f))) << "角の法線が自分の面の法線でない(面をまたいで混ざった)";
}

// 滑らかな球: 1/8 まで粗くしても、頂点は球面の近くに残り、法線は球の法線(位置の向き)から大きく外れない。継ぎ目が無いので頂点を分けない
// (足した頂点の数 = 出力の位置の数以下)。
TEST(MeshletCookTest, HoppeKeepsSphereSmooth)
{
	RenderMeshData mesh{ MakeIcosphere(4) };
	std::vector<uint32_t> remap{ ExactPositionRemap(mesh) };
	const double sourceArea{ TriangleAreaSum(mesh, mesh.indices) };
	const HoppeSimplifyResult result{ SimplifyHoppe(mesh, remap, {}, mesh.indices, HoppeSimplifySettings{}, mesh.indices.size() / 8 / 3 * 3) };
	ASSERT_LE(result.indices.size(), mesh.indices.size() / 8);
	ASSERT_GE(result.indices.size(), mesh.indices.size() / 8 * 9 / 10) << "簡約しすぎ(面が消えた)";
	EXPECT_GE(TriangleAreaSum(mesh, result.indices), 0.95 * sourceArea) << "球の面積が失われた";
	float worstRadius{ 0.0f };
	float worstDot{ 1.0f };
	std::set<uint32_t> used{};
	std::set<PositionKey> positions{};
	for (const uint32_t v : result.indices)
	{
		used.insert(v);
		positions.insert(PositionOf(mesh, v));
		const float* const p{ mesh.vertices[v].position };
		const float l{ std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]) };
		worstRadius = std::max(worstRadius, std::fabs(l - 1.0f));
		worstDot = std::min(worstDot, NormalDot(mesh, v, { p[0] / l, p[1] / l, p[2] / l }));
	}
	std::printf("[hoppe] sphere: %zu tris, worst |r - 1| %.4f, worst normal %.2f deg\n", result.indices.size() / 3, static_cast<double>(worstRadius),
		Math::RadiansToDegrees(std::acos(std::clamp(worstDot, -1.0f, 1.0f))));
	EXPECT_LT(worstRadius, 0.03f) << "頂点が球面から離れた";
	EXPECT_GT(worstDot, std::cos(Math::DegreesToRadians(10.0f))) << "法線が球の法線から外れた";
	EXPECT_EQ(used.size(), positions.size()) << "継ぎ目の無い球で頂点を分けた";
}

// 薄い板(1 × 0.01 × 1 の箱)を 1/16 まで粗くしても、厚みの中央へ潰れない: 出力の y の幅は元の厚みの 90% 以上、表面積は元の 90% 以上。
TEST(MeshletCookTest, HoppeDoesNotCollapseThinPlate)
{
	RenderMeshData mesh{ MakeHardEdgedCube(16) };
	const float halfThickness{ 0.005f };
	for (StaticMeshVertex& v : mesh.vertices)
	{
		v.position[1] *= halfThickness;
	}
	std::vector<uint32_t> remap{ ExactPositionRemap(mesh) };
	const double sourceArea{ TriangleAreaSum(mesh, mesh.indices) };
	const HoppeSimplifyResult result{ SimplifyHoppe(mesh, remap, {}, mesh.indices, HoppeSimplifySettings{}, mesh.indices.size() / 16 / 3 * 3) };
	ASSERT_LT(result.indices.size(), mesh.indices.size() / 4);
	float lo{ FLT_MAX }, hi{ -FLT_MAX };
	for (const uint32_t v : result.indices)
	{
		lo = std::min(lo, mesh.vertices[v].position[1]);
		hi = std::max(hi, mesh.vertices[v].position[1]);
	}
	const double area{ TriangleAreaSum(mesh, result.indices) };
	std::printf("[hoppe] thin plate: %zu tris, y extent %.5f (source %.5f), area %.4f (source %.4f)\n", result.indices.size() / 3,
		static_cast<double>(hi - lo), 2.0 * halfThickness, area, sourceArea);
	EXPECT_GE(hi - lo, 0.9f * 2.0f * halfThickness) << "薄い板が厚みの中央へ潰れた";
	EXPECT_GE(area, 0.9 * sourceArea) << "薄い板の面積が失われた";
}

// §21 の診断の経路(opt-in): 重みの固定・二次形式の持ち越し(Carry)・memoryless でも DAG の外周は変わらず(ひび割れなし)、誤差は単調で、
// 経路が実際に使われる(結果が従来と違う)。持ち越しは 1 回の呼び出しなら従来(同じ重み)とバイト一致し、段を重ねても二次形式の面積が
// LOD0 の面積のまま(縮約で足すだけ = 作り直していない)。memoryless の 1 回の簡約でも球は滑らか。
TEST(MeshletCookTest, HoppeQuadricUpdateModes)
{
	const uint32_t cells{ 64 };
	const RenderMeshData source{ MakeShadedGridMesh(cells, 1.5f, true) };
	// 固定は HoppeKeepsDagWatertightAndLockedVertices と同じ(外周 + 1 列)。pinnedVertexLock は span なので、固定の配列は呼び出しの間生かしておく。
	std::vector<unsigned char> pinned{ OuterRingLock(source, cells) };
	for (uint32_t z = 0; z <= cells; ++z)
	{
		pinned[z * (cells + 1) + 21u] = meshopt_SimplifyVertex_Lock;
	}
	RenderMeshData fixedWeights{ source };
	{
		MeshletBuildOptions options{ HoppeOptions() };
		options.pinnedVertexLock = pinned;
		options.hoppe.weightsFromSource = true;
		BuildMeshlets(fixedWeights, options);
	}
	for (const HoppeQuadricUpdate update : { HoppeQuadricUpdate::Carry, HoppeQuadricUpdate::Memoryless })
	{
		const char* const label{ update == HoppeQuadricUpdate::Carry ? "持ち越し" : "memoryless" };
		RenderMeshData mesh{ source };
		MeshletBuildOptions options{ HoppeOptions() };
		options.pinnedVertexLock = pinned;
		options.hoppe.weightsFromSource = true;
		options.hoppe.quadricUpdate = update;
		BuildMeshlets(mesh, options);
		ASSERT_FALSE(mesh.dagGroups.empty()) << label;
		EXPECT_EQ(CountDagGroupsWithBoundaryMismatch(mesh), 0u) << label << ": グループの外周が変わった(ひび割れ)";
		for (const MeshletCullInfo& info : mesh.meshletCullInfo)
		{
			if (info.parentError < FLT_MAX)
			{
				EXPECT_GE(info.parentError, info.lodError) << label << ": 誤差が単調でない";
			}
		}
		ExpectBoundsCoverDrawnGeometry(mesh, label);
		const bool sameAsRebuild{ mesh.vertices.size() == fixedWeights.vertices.size() && mesh.meshletVertices == fixedWeights.meshletVertices
			&& 0 == std::memcmp(mesh.vertices.data(), fixedWeights.vertices.data(), mesh.vertices.size() * sizeof(StaticMeshVertex)) };
		EXPECT_FALSE(sameAsRebuild) << label << ": 従来(段で作り直す)と同じ結果 = 経路が使われていない";
	}

	// 持ち越し: 1 回の呼び出しでは従来(同じ重み)とバイト一致。2 段重ねた後も、出力の頂点の二次形式の面積 = LOD0 の面積。
	{
		const RenderMeshData sphere{ MakeIcosphere(4) };
		RenderMeshData plainMesh{ sphere };
		std::vector<uint32_t> plainRemap{ ExactPositionRemap(plainMesh) };
		HoppeSimplifySettings settings{};
		settings.reference = ComputeHoppeWeightReference(plainMesh, plainRemap, plainMesh.indices);
		const size_t target{ sphere.indices.size() / 2 / 3 * 3 };
		const HoppeSimplifyResult plain{ SimplifyHoppe(plainMesh, plainRemap, {}, sphere.indices, settings, target) };

		RenderMeshData carryMesh{ sphere };
		std::vector<uint32_t> carryRemap{ ExactPositionRemap(carryMesh) };
		HoppeQuadricStore store{};
		store.Initialize(carryMesh, carryRemap, {}, sphere.indices, settings);
		EXPECT_NEAR(store.AreaSum(sphere.indices), TriangleAreaSum(sphere, sphere.indices), 1.0e-9 * TriangleAreaSum(sphere, sphere.indices));
		const HoppeSimplifyResult first{ SimplifyHoppe(carryMesh, carryRemap, {}, sphere.indices, settings, target, &store) };
		EXPECT_EQ(first.indices, plain.indices) << "持ち越しの 1 回目が従来と違う";
		ASSERT_EQ(carryMesh.vertices.size(), plainMesh.vertices.size());
		EXPECT_EQ(0, std::memcmp(carryMesh.vertices.data(), plainMesh.vertices.data(), carryMesh.vertices.size() * sizeof(StaticMeshVertex)));
		store.Commit(first);
		store.EndLevel();
		const HoppeSimplifyResult second{ SimplifyHoppe(carryMesh, carryRemap, {}, first.indices, settings, first.indices.size() / 2 / 3 * 3, &store) };
		store.Commit(second);
		store.EndLevel();
		ASSERT_LT(second.indices.size(), first.indices.size());
		const double sourceArea{ TriangleAreaSum(sphere, sphere.indices) };
		const double carried{ store.AreaSum(second.indices) };
		std::printf("[hoppe] carry: source area %.6f, carried quadric area %.6f, current area %.6f\n", sourceArea, carried,
			TriangleAreaSum(carryMesh, second.indices));
		EXPECT_NEAR(carried, sourceArea, 1.0e-6 * sourceArea) << "持ち越した二次形式の面積が LOD0 の面積と違う(作り直した / 二重に足した / 反映していない)";
	}

	// memoryless の 1 回の簡約: 球は滑らか(HoppeKeepsSphereSmooth と同じしきい値)。
	{
		RenderMeshData mesh{ MakeIcosphere(4) };
		std::vector<uint32_t> remap{ ExactPositionRemap(mesh) };
		HoppeSimplifySettings settings{};
		settings.quadricUpdate = HoppeQuadricUpdate::Memoryless;
		const HoppeSimplifyResult result{ SimplifyHoppe(mesh, remap, {}, mesh.indices, settings, mesh.indices.size() / 8 / 3 * 3) };
		ASSERT_LE(result.indices.size(), mesh.indices.size() / 8);
		ASSERT_GE(result.indices.size(), mesh.indices.size() / 8 * 9 / 10);
		float worstRadius{ 0.0f };
		float worstDot{ 1.0f };
		for (const uint32_t v : result.indices)
		{
			const float* const p{ mesh.vertices[v].position };
			const float l{ std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]) };
			worstRadius = std::max(worstRadius, std::fabs(l - 1.0f));
			worstDot = std::min(worstDot, NormalDot(mesh, v, { p[0] / l, p[1] / l, p[2] / l }));
		}
		EXPECT_LT(worstRadius, 0.03f) << "memoryless: 頂点が球面から離れた";
		EXPECT_GT(worstDot, std::cos(Math::DegreesToRadians(10.0f))) << "memoryless: 法線が球の法線から外れた";
	}
}

// §23 の組み合わせ(memoryless + 今の重み + グループ 16 + 小さな部品の多いグループだけ持ち越す)。格子(1 つの連結成分)と、
// 後ろのサブメッシュに足した小さな閉じた箱 400 個(各 12 枚 = 連結成分の平均 12 枚)で、持ち越すグループと memoryless のグループが両方できる。
// - 決定性(バイト一致)・グループの外周が変わらない(ひび割れなし)・固定した列は親の段にも同じ位置で残る・誤差が単調・境界が描く形を覆う。
// - 両方の経路が使われる(持ち越したグループ > 0 かつ < 全グループ)。切り替えを外した結果と違う。
TEST(MeshletCookTest, HoppeCombinedVariantCarriesOnlySmallPartGroups)
{
	const uint32_t cells{ 64 };
	RenderMeshData source{ MakeShadedGridMesh(cells, 1.5f, false) };
	{
		const uint32_t first{ static_cast<uint32_t>(source.indices.size()) };
		for (uint32_t j = 0; j < 20; ++j)
		{
			for (uint32_t i = 0; i < 20; ++i)
			{
				const float c[3]{ 1.5f + static_cast<float>(i), 0.5f, static_cast<float>(cells) + 2.0f + static_cast<float>(j) };
				const uint32_t base{ static_cast<uint32_t>(source.vertices.size()) };
				for (uint32_t k = 0; k < 8; ++k)
				{
					const float d[3]{ (k & 1u) != 0 ? 1.0f : -1.0f, (k & 2u) != 0 ? 1.0f : -1.0f, (k & 4u) != 0 ? 1.0f : -1.0f };
					StaticMeshVertex v{};
					const float inv{ 1.0f / std::sqrt(3.0f) };
					for (uint32_t a = 0; a < 3; ++a)
					{
						v.position[a] = c[a] + 0.15f * d[a];
						v.normal[a] = d[a] * inv;
					}
					// 接線 = 法線に直交する単位ベクトル(x 軸を法線へ直交化)、w = 1。
					const float dot{ v.normal[0] };
					const float t[3]{ 1.0f - dot * v.normal[0], -dot * v.normal[1], -dot * v.normal[2] };
					const float tl{ std::sqrt(t[0] * t[0] + t[1] * t[1] + t[2] * t[2]) };
					for (uint32_t a = 0; a < 3; ++a)
					{
						v.tangent[a] = t[a] / tl;
					}
					v.tangent[3] = 1.0f;
					v.uv[0] = 0.5f + 0.5f * d[0];
					v.uv[1] = 0.5f + 0.5f * d[2];
					source.vertices.push_back(v);
				}
				// 角 k = x + 2y + 4z。外向きの巡回(-X, +X, -Y, +Y, -Z, +Z の各面を 2 枚)。
				const uint32_t quads[6][4]{ { 0, 4, 6, 2 }, { 1, 3, 7, 5 }, { 0, 1, 5, 4 }, { 2, 6, 7, 3 }, { 0, 2, 3, 1 }, { 4, 5, 7, 6 } };
				for (const auto& q : quads)
				{
					source.indices.insert(source.indices.end(), { base + q[0], base + q[1], base + q[2], base + q[0], base + q[2], base + q[3] });
				}
			}
		}
		source.subMeshes.back().indexCount += static_cast<uint32_t>(source.indices.size()) - first;
		source.boundsMax = Vector3f{ static_cast<float>(cells), 1.5f, static_cast<float>(cells) + 22.0f };
		source.boundsMin = Vector3f{ 0.0f, -1.5f, 0.0f };
	}
	std::vector<unsigned char> pinned{ OuterRingLock(source, cells) };
	std::set<PositionKey> pinnedPositions{};
	for (uint32_t z = 0; z <= cells; ++z)
	{
		const uint32_t v{ z * (cells + 1) + 21u };
		pinned[v] = meshopt_SimplifyVertex_Lock;
		pinnedPositions.insert(PositionOf(source, v));
	}
	const auto build = [&](const float carryMeanTriangles, MeshletBuildDiagnostics* const diagnostics)
	{
		RenderMeshData mesh{ source };
		MeshletBuildOptions options{ HoppeOptions() };
		options.pinnedVertexLock = pinned;
		options.hoppe.quadricUpdate = HoppeQuadricUpdate::Memoryless;
		options.groupTargetClusters = 16;
		options.hoppeCarrySmallPartsMeanTriangles = carryMeanTriangles;
		options.diagnostics = diagnostics;
		BuildMeshlets(mesh, options);
		return mesh;
	};
	MeshletBuildDiagnostics diagnostics{};
	const RenderMeshData mesh{ build(32.0f, &diagnostics) };
	ASSERT_FALSE(mesh.dagGroups.empty());
	EXPECT_EQ(0, std::memcmp(mesh.vertices.data(), source.vertices.data(), source.vertices.size() * sizeof(StaticMeshVertex))) << "元の頂点が書き換わった";
	EXPECT_EQ(CountDagGroupsWithBoundaryMismatch(mesh), 0u) << "グループの外周が変わった(ひび割れ)";
	for (const MeshletCullInfo& info : mesh.meshletCullInfo)
	{
		if (info.parentError < FLT_MAX)
		{
			EXPECT_GE(info.parentError, info.lodError) << "誤差が単調でない";
		}
	}
	ExpectBoundsCoverDrawnGeometry(mesh, "組み合わせ");
	uint32_t checkedGroups{ 0 };
	for (const MeshletDagGroup& group : mesh.dagGroups)
	{
		std::set<PositionKey> memberPinned{};
		for (const std::array<PositionKey, 3>& t : PositionTrianglesOf(mesh, group.members))
		{
			for (const PositionKey& p : t)
			{
				if (pinnedPositions.contains(p))
				{
					memberPinned.insert(p);
				}
			}
		}
		std::set<PositionKey> generatedPositions{};
		for (const std::array<PositionKey, 3>& t : PositionTrianglesOf(mesh, group.generated))
		{
			generatedPositions.insert(t.begin(), t.end());
		}
		for (const PositionKey& p : memberPinned)
		{
			EXPECT_TRUE(generatedPositions.contains(p)) << "固定した頂点が親の段で消えた / 動いた";
		}
		checkedGroups += memberPinned.empty() ? 0u : 1u;
	}
	EXPECT_GT(checkedGroups, 0u);
	uint64_t groups{ 0 }, carried{ 0 };
	for (const MeshletBuildLevelDiagnostics& level : diagnostics.levels)
	{
		groups += level.groupsVertexUpdated;
		carried += level.hoppeCarryGroups;
	}
	std::printf("[hoppe] combined: groups %llu carried %llu\n", static_cast<unsigned long long>(groups), static_cast<unsigned long long>(carried));
	EXPECT_GT(carried, 0u) << "小さな部品のグループを持ち越していない";
	EXPECT_LT(carried, groups) << "格子のグループまで持ち越した";
	// 決定性と、切り替えを外した結果との違い(経路が使われる)。
	const RenderMeshData again{ build(32.0f, nullptr) };
	ExpectSameCookOutput(again, mesh, "同じ入力");
	const RenderMeshData plain{ build(0.0f, nullptr) };
	const bool samePlain{ plain.vertices.size() == mesh.vertices.size() && plain.meshletVertices == mesh.meshletVertices
		&& 0 == std::memcmp(plain.vertices.data(), mesh.vertices.data(), mesh.vertices.size() * sizeof(StaticMeshVertex)) };
	EXPECT_FALSE(samePlain) << "持ち越しの切り替えを外した結果と同じ = 経路が使われていない";
}

// 決定性: 同じ入力から同じバイト(頂点・追加属性・クラスタ・DAG・木)。
TEST(MeshletCookTest, HoppeIsDeterministic)
{
	const RenderMeshData source{ MakeShadedGridMesh(64, 1.5f, true) };
	RenderMeshData a{ source };
	RenderMeshData b{ source };
	BuildMeshlets(a, HoppeOptions());
	BuildMeshlets(b, HoppeOptions());
	ASSERT_GT(a.vertices.size(), source.vertices.size());
	ExpectSameCookOutput(a, b, "同じ入力");
}

// SkinnedMesh(ウェイトの並列配列)と集合体(植生)では使わない: 既定の cook とバイト一致する。
TEST(MeshletCookTest, HoppeIsIgnoredForSkinnedAndAggregate)
{
	const RenderMeshData source{ MakeShadedGridMesh(48, 1.5f, false) };
	{
		RenderMeshData plain{ source };
		BuildMeshlets(plain, MeshletBuildOptions{});
		SkinnedRenderMeshData skinned{};
		skinned.base = source;
		skinned.weights.resize(source.vertices.size(), SkinWeight{ { 0, 0, 0, 0 }, { 65535, 0, 0, 0 } });
		BuildSkinnedMeshlets(skinned, HoppeOptions());
		EXPECT_EQ(skinned.base.vertices.size(), skinned.weights.size()) << "スキンの頂点とウェイトの数が合わない";
		ExpectSameCookOutput(skinned.base, plain, "SkinnedMesh");
	}
	{
		RenderMeshData aggregate{ source };
		MeshletBuildOptions aggregateOptions{};
		aggregateOptions.aggregateGeometry = true;
		BuildMeshlets(aggregate, aggregateOptions);
		RenderMeshData both{ source };
		MeshletBuildOptions bothOptions{ HoppeOptions() };
		bothOptions.aggregateGeometry = true;
		BuildMeshlets(both, bothOptions);
		ExpectSameCookOutput(both, aggregate, "集合体");
	}
}

TEST(MeshletCookTest, BoundsContainDecodedTriangles)
{
	struct Case final
	{
		const char* label;
		uint32_t cells;
		float cellSize;
		float amplitude;
		float origin[3];
	};
	const Case cases[]{
		{ "既定格子", 64, 0.137f, 0.9f, { -3.3f, 0.21f, 1.7f } },
		// 三角形が格子(0.49mm)と同じ大きさ: 丸めで法線が大きく回る・面積 0 になる。
		{ "微小三角形", 48, 0.0009f, 0.004f, { 0.4f, 1.1f, -0.2f } },
		// 32m を超える: step が粗くなる(2^-10 以下)。
		{ "粗い格子", 64, 1.37f, 6.0f, { -40.0f, -2.0f, -41.0f } },
		// 原点から遠い: 格子 index が 2^24 を超え、bias の float 化が丸まる。
		{ "原点から遠い", 48, 0.137f, 0.9f, { 20011.3f, -9000.7f, 15003.1f } },
	};
	for (const Case& c : cases)
	{
		RenderMeshData mesh{ MakeOffLatticeGridMesh(c.cells, c.cellSize, c.amplitude, c.origin) };
		BuildMeshlets(mesh);
		ASSERT_FALSE(mesh.meshlets.empty()) << c.label;
		ExpectBoundsCoverDrawnGeometry(mesh, c.label);
	}
}

// 量子化ずれの上界(インスタンス球を広げる量)は、AABB 内のどの点の実測ずれも下回らない。小さすぎもしない
// (既定格子・原点付近なら √3/2·step を少し上回る程度)。
TEST(MeshletCookTest, QuantizationSlackBoundsTheDecodeError)
{
	struct Box final
	{
		float lo[3];
		float hi[3];
	};
	const Box boxes[]{
		{ { -1.0f, -0.5f, -2.0f }, { 3.0f, 2.5f, 1.0f } },
		{ { -200.0f, -50.0f, -180.0f }, { 220.0f, 90.0f, 160.0f } },
		{ { 20000.0f, -9001.0f, 15000.0f }, { 20009.0f, -8995.0f, 15007.0f } },
		{ { -70000.5f, 3.0f, 3.0f }, { -69990.25f, 9.0f, 9.0f } },
	};
	uint32_t state{ 12345u };
	const auto unit{ [&]()
	{
		state = state * 1664525u + 1013904223u;
		return static_cast<float>(state >> 8) / 16777215.0f; // [0, 1]
	} };
	for (const Box& box : boxes)
	{
		const MeshVertexQuantization quant{ ComputeMeshVertexQuantization(box.lo, box.hi) };
		const float slack{ MeshVertexQuantizationSlack(quant, box.lo, box.hi) };
		double worst{ 0.0 };
		for (uint32_t i = 0; i < 20000; ++i)
		{
			float p[3];
			for (uint32_t axis = 0; axis < 3; ++axis)
			{
				// 端(min / max ちょうど)も踏む。
				const float t{ i < 8 ? static_cast<float>((i >> axis) & 1u) : unit() };
				p[axis] = box.lo[axis] + (box.hi[axis] - box.lo[axis]) * t;
				p[axis] = (std::min)((std::max)(p[axis], box.lo[axis]), box.hi[axis]);
			}
			float drawn[3];
			SnapMeshVertexPosition(p, quant, drawn);
			const double dx{ static_cast<double>(drawn[0]) - p[0] }, dy{ static_cast<double>(drawn[1]) - p[1] }, dz{ static_cast<double>(drawn[2]) - p[2] };
			worst = (std::max)(worst, std::sqrt(dx * dx + dy * dy + dz * dz));
		}
		EXPECT_LE(worst, static_cast<double>(slack)) << "lo.x=" << box.lo[0] << " step=" << quant.step;
		EXPECT_GE(slack, 0.8660254f * quant.step) << "丸めの半格子ぶんを下回っている";
	}
	// 格子指数の下限でも 65535 格子に収まらない巨大なメッシュ: 頂点がクランプされるので上界は出せない = 「落とさない」値を返す。
	const float hugeLo[3]{ 1.3743895e11f, 0.0f, 0.0f }; // 2^37
	const float hugeHi[3]{ 2.7487791e11f, 1.0f, 1.0f }; // 2^38
	const MeshVertexQuantization hugeQuant{ ComputeMeshVertexQuantization(hugeLo, hugeHi) };
	EXPECT_EQ(MeshVertexQuantizationSlack(hugeQuant, hugeLo, hugeHi), kMeshVertexQuantizationSlackUnbounded);
	// 既定格子・原点付近: 上界は √3/2·step(0.42mm)からほとんど膨らまない。
	const MeshVertexQuantization nearQuant{ ComputeMeshVertexQuantization(boxes[0].lo, boxes[0].hi) };
	EXPECT_LT(MeshVertexQuantizationSlack(nearQuant, boxes[0].lo, boxes[0].hi), 0.88f * nearQuant.step);
}

namespace
{
	// 階層カリングの木(MeshletHierarchyCull.md)を CPU で辿る。ノードの投影誤差 = maxParentError / max(距離 − 半径, 1e-3)(× 1)。
	// 戻り値 = 捨てられなかった葉のメンバー(候補)。
	std::set<uint32_t> TraverseHierarchy(const std::vector<uint32_t>& words, const float camera[3], const float threshold)
	{
		using namespace meshlet_hierarchy;
		std::set<uint32_t> candidates{};
		const uint32_t levelCount{ words[0] };
		const uint32_t nodeCount{ words[1] };
		const uint32_t nodesOffset{ NodesWordOffset(levelCount) };
		const auto* nodes{ reinterpret_cast<const MeshletHierarchyNode*>(words.data() + nodesOffset) };
		const uint32_t* members{ words.data() + nodesOffset + nodeCount * kNodeWords };
		std::vector<uint32_t> stack{};
		for (uint32_t level = 0; level < levelCount; ++level)
		{
			stack.push_back(words[kHeaderWords + level]);
		}
		while (!stack.empty())
		{
			const uint32_t i{ stack.back() };
			stack.pop_back();
			const MeshletHierarchyNode& node{ nodes[i] };
			const float dx{ node.center[0] - camera[0] };
			const float dy{ node.center[1] - camera[1] };
			const float dz{ node.center[2] - camera[2] };
			const float centerDistance{ std::sqrt(dx * dx + dy * dy + dz * dz) };
			const float distance{ std::max(centerDistance - node.radius, 1.0e-3f) };
			const float farthest{ std::max(centerDistance + node.radius, 1.0e-3f) };
			if (node.maxParentError / distance <= threshold || node.minSelfError / farthest > threshold)
			{
				continue; // 下のどのグループの親も十分細かい / 下のどのクラスタも粗すぎる = 切り口に入るクラスタが無い
			}
			for (uint32_t k = 0; k < node.memberCount; ++k)
			{
				candidates.insert(members[node.memberOffset + k]);
			}
			for (uint32_t c = 0; c < node.childCount; ++c)
			{
				stack.push_back(node.firstChild + c);
			}
		}
		return candidates;
	}

	float ProjectedError(const float center[3], const float radius, const float error, const float camera[3])
	{
		const float dx{ center[0] - camera[0] };
		const float dy{ center[1] - camera[1] };
		const float dz{ center[2] - camera[2] };
		return error / std::max(std::sqrt(dx * dx + dy * dy + dz * dz) - radius, 1.0e-3f);
	}
}

// 階層カリングの木: 全クラスタを葉のメンバーでちょうど 1 回覆い(検証)、木で辿った候補が平らな切り口(自分の誤差 ≤ T < 親の誤差)を
// 1 つも落とさず、遠い視点では実際に枝を捨てる(候補 < 全クラスタ)。
TEST(MeshletCookTest, HierarchyNeverDropsCutClustersAndPrunes)
{
	RenderMeshData mesh{ MakeGridMesh(128, 128, /*amplitude*/ 2.0f) };
	BuildMeshlets(mesh);
	ASSERT_FALSE(mesh.meshletHierarchy.empty()) << "DAG を持つメッシュは木を持つ";
	const char* reason{ nullptr };
	ASSERT_TRUE(ValidateMeshletHierarchy(Span<const uint32_t>{ mesh.meshletHierarchy.data(), mesh.meshletHierarchy.size() },
		static_cast<uint32_t>(mesh.meshlets.size()), &reason)) << reason;
	EXPECT_EQ(mesh.meshletHierarchy[0], 1u) << "森は 1 本の木にまとめる(超根。MeshletHierarchyCull.md §8.1)";
	EXPECT_GE(MeshletHierarchyDepth(Span<const uint32_t>{ mesh.meshletHierarchy.data(), mesh.meshletHierarchy.size() }), 3u)
		<< "前提: 超根 → 段の木 → 葉で 3 段以上";

	const float cameras[][3]{ { 64.0f, 30.0f, 64.0f }, { -200.0f, 50.0f, 64.0f }, { 64.0f, 2000.0f, 64.0f }, { 10.0f, 3.0f, 10.0f } };
	uint32_t prunedViews{ 0 };
	for (const auto& camera : cameras)
	{
		for (const float threshold : { 0.002f, 0.01f })
		{
			const std::set<uint32_t> candidates{ TraverseHierarchy(mesh.meshletHierarchy, camera, threshold) };
			uint32_t cutCount{ 0 };
			for (uint32_t c = 0; c < static_cast<uint32_t>(mesh.meshlets.size()); ++c)
			{
				const MeshletCullInfo& info{ mesh.meshletCullInfo[c] };
				const bool selfOk{ ProjectedError(info.lodCenter, info.lodRadius, info.lodError, camera) <= threshold };
				const bool isRoot{ info.parentError > 1.0e30f };
				const bool parentTooCoarse{ isRoot || ProjectedError(info.parentCenter, info.parentRadius, info.parentError, camera) > threshold };
				if (selfOk && parentTooCoarse)
				{
					++cutCount;
					EXPECT_TRUE(candidates.count(c) != 0) << "木が切り口のクラスタ " << c << " を捨てた(閾値 " << threshold << ")";
				}
			}
			EXPECT_GT(cutCount, 0u);
			prunedViews += candidates.size() < mesh.meshlets.size() / 2 ? 1u : 0u;
		}
	}
	EXPECT_GE(prunedViews, 4u) << "遠い視点で枝が捨てられていない(候補が全クラスタの半分以上)";
}

// 壊れた木は検証が弾く(ロード時はエラー + 木なし。MeshletHierarchyCull.md §4)。
TEST(MeshletCookTest, HierarchyValidationRejectsBrokenTrees)
{
	RenderMeshData mesh{ MakeGridMesh(64, 64, /*amplitude*/ 2.0f) };
	BuildMeshlets(mesh);
	ASSERT_FALSE(mesh.meshletHierarchy.empty());
	const uint32_t clusterCount{ static_cast<uint32_t>(mesh.meshlets.size()) };
	const auto valid = [clusterCount](const std::vector<uint32_t>& words)
	{
		return ValidateMeshletHierarchy(Span<const uint32_t>{ words.data(), words.size() }, clusterCount);
	};
	ASSERT_TRUE(valid(mesh.meshletHierarchy));
	using namespace meshlet_hierarchy;
	const uint32_t nodesOffset{ NodesWordOffset(mesh.meshletHierarchy[0]) };
	const uint32_t nodeCount{ mesh.meshletHierarchy[1] };
	const auto nodeAt = [&](std::vector<uint32_t>& words, const uint32_t i) { return reinterpret_cast<MeshletHierarchyNode*>(words.data() + nodesOffset) + i; };
	uint32_t internal{ nodeCount };
	for (uint32_t i = 0; i < nodeCount && internal == nodeCount; ++i)
	{
		internal = nodeAt(mesh.meshletHierarchy, i)->memberCount == 0 ? i : nodeCount;
	}
	ASSERT_LT(internal, nodeCount) << "前提: 内部ノードがある";
	{
		std::vector<uint32_t> broken{ mesh.meshletHierarchy };
		nodeAt(broken, internal)->maxParentError = 0.0f; // 子より小さい誤差
		EXPECT_FALSE(valid(broken)) << "誤差が子より小さい内部ノード";
	}
	{
		std::vector<uint32_t> broken{ mesh.meshletHierarchy };
		nodeAt(broken, internal)->radius *= 0.5f; // 子を包まない
		EXPECT_FALSE(valid(broken)) << "子を包まない内部ノード";
	}
	{
		std::vector<uint32_t> broken{ mesh.meshletHierarchy };
		const uint32_t membersOffset{ nodesOffset + nodeCount * kNodeWords };
		broken[membersOffset + 1] = broken[membersOffset]; // メンバーの重複(と欠落)
		EXPECT_FALSE(valid(broken)) << "メンバーの重複";
	}
	{
		std::vector<uint32_t> broken{ mesh.meshletHierarchy };
		nodeAt(broken, internal)->firstChild = internal; // 子が自分より前(進まない)
		EXPECT_FALSE(valid(broken)) << "子の範囲が不正";
	}
	{
		std::vector<uint32_t> broken{ mesh.meshletHierarchy };
		nodeAt(broken, internal)->childCount = 0; // 子の無い内部ノード(メンバーも無い)
		EXPECT_FALSE(valid(broken)) << "子もメンバーも無いノード";
	}
	EXPECT_FALSE(ValidateMeshletHierarchy(Span<const uint32_t>{ mesh.meshletHierarchy.data(), mesh.meshletHierarchy.size() }, clusterCount + 1))
		<< "クラスタ数と合わない";
	{
		// 木の数の上限(走査のシェーダの段の生存表 = kMaxTrees 語)。超えた木は黙って落ちるのでロード時に弾く。上限以外の条件は
		// 全部満たす森(木 = 葉 1 枚ずつ・メンバー 1 個ずつ)を作り、上限ちょうどは通り、1 本多いと落ちることを見る。
		const auto makeLeafForest = [](const uint32_t trees)
		{
			const uint32_t nodesOffset{ NodesWordOffset(trees) };
			std::vector<uint32_t> words(nodesOffset + trees * kNodeWords + trees, 0u);
			words[0] = trees;
			words[1] = trees;
			words[2] = trees;
			words[3] = kFormatVersion;
			for (uint32_t t = 0; t <= trees; ++t)
			{
				words[kHeaderWords + t] = t;
			}
			auto* nodes{ reinterpret_cast<MeshletHierarchyNode*>(words.data() + nodesOffset) };
			for (uint32_t t = 0; t < trees; ++t)
			{
				nodes[t].radius = 1.0f;
				nodes[t].maxParentError = 1.0f;
				nodes[t].minSelfError = 0.5f;
				nodes[t].memberOffset = t;
				nodes[t].memberCount = 1;
				words[nodesOffset + trees * kNodeWords + t] = t;
			}
			return words;
		};
		const std::vector<uint32_t> atLimit{ makeLeafForest(kMaxTrees) };
		EXPECT_TRUE(ValidateMeshletHierarchy(Span<const uint32_t>{ atLimit.data(), atLimit.size() }, kMaxTrees)) << "前提: 上限ちょうどの森は通る";
		const std::vector<uint32_t> overLimit{ makeLeafForest(kMaxTrees + 1) };
		EXPECT_FALSE(ValidateMeshletHierarchy(Span<const uint32_t>{ overLimit.data(), overLimit.size() }, kMaxTrees + 1)) << "木の数が上限を超える";
	}
	{
		// 子の数の上限(段のカーネルは 8 レーン = 1 件): 根 1 つ + 葉 N 枚の木(他の条件は全部満たす)。8 は通り、9 は落ちる。
		const auto makeStarTree = [](const uint32_t leaves)
		{
			const uint32_t nodesOffset{ NodesWordOffset(1) };
			std::vector<uint32_t> words(nodesOffset + (1 + leaves) * kNodeWords + leaves, 0u);
			words[0] = 1;
			words[1] = 1 + leaves;
			words[2] = leaves;
			words[3] = kFormatVersion;
			words[kHeaderWords + 0] = 0;
			words[kHeaderWords + 1] = 1 + leaves;
			auto* nodes{ reinterpret_cast<MeshletHierarchyNode*>(words.data() + nodesOffset) };
			nodes[0].radius = 10.0f;
			nodes[0].maxParentError = 1.0f;
			nodes[0].minSelfError = 0.5f;
			nodes[0].firstChild = 1;
			nodes[0].childCount = leaves;
			for (uint32_t t = 0; t < leaves; ++t)
			{
				nodes[1 + t].radius = 1.0f;
				nodes[1 + t].maxParentError = 1.0f;
				nodes[1 + t].minSelfError = 0.5f;
				nodes[1 + t].memberOffset = t;
				nodes[1 + t].memberCount = 1;
				words[nodesOffset + (1 + leaves) * kNodeWords + t] = t;
			}
			return words;
		};
		const std::vector<uint32_t> eight{ makeStarTree(kMaxChildren) };
		EXPECT_TRUE(ValidateMeshletHierarchy(Span<const uint32_t>{ eight.data(), eight.size() }, kMaxChildren)) << "前提: 子 8 の木は通る";
		const std::vector<uint32_t> nine{ makeStarTree(kMaxChildren + 1) };
		EXPECT_FALSE(ValidateMeshletHierarchy(Span<const uint32_t>{ nine.data(), nine.size() }, kMaxChildren + 1)) << "子の数が上限を超える";
	}
	{
		std::vector<uint32_t> broken{ mesh.meshletHierarchy };
		const uint32_t child{ nodeAt(broken, internal)->firstChild };
		nodeAt(broken, child)->firstChild = nodeAt(broken, internal)->firstChild; // 子が自分の兄弟を子として指す(親が 2 つ)
		nodeAt(broken, child)->childCount = 1;
		nodeAt(broken, child)->memberCount = 0;
		EXPECT_FALSE(valid(broken)) << "親が 2 つあるノード";
	}
	{
		// 葉とクラスタの対応(カリング情報と突き合わせる): 根のクラスタの葉の誤差を 0 にすると、捨てられうる葉になる。
		const Span<const MeshletCullInfo> cullInfo{ mesh.meshletCullInfo.data(), mesh.meshletCullInfo.size() };
		ASSERT_TRUE(ValidateMeshletHierarchy(Span<const uint32_t>{ mesh.meshletHierarchy.data(), mesh.meshletHierarchy.size() },
			clusterCount, nullptr, cullInfo));
		std::vector<uint32_t> broken{ mesh.meshletHierarchy };
		// 根のクラスタの葉(誤差 FLT_MAX・メンバーあり)。森は超根の下にまとまるので、ノードを走査して探す。
		uint32_t rootLeaf{ nodeCount };
		for (uint32_t i = 0; i < nodeCount && rootLeaf == nodeCount; ++i)
		{
			if (nodeAt(broken, i)->memberCount > 0 && nodeAt(broken, i)->maxParentError == FLT_MAX)
			{
				rootLeaf = i;
			}
		}
		ASSERT_LT(rootLeaf, nodeCount) << "前提: 根のクラスタの葉がある";
		nodeAt(broken, rootLeaf)->maxParentError = 0.0f;
		EXPECT_TRUE(valid(broken)) << "前提: 形だけの検証では通る";
		EXPECT_FALSE(ValidateMeshletHierarchy(Span<const uint32_t>{ broken.data(), broken.size() }, clusterCount, nullptr, cullInfo))
			<< "根のクラスタの葉が捨てられうる";
	}
}

// 壊れた木を持つファイルもロードは成功し、木なしになる(描画は続く。ロード時の検証 = MeshletHierarchyCull.md §2.1)。
TEST(MeshletCookTest, BrokenHierarchyLoadsAsNoHierarchy)
{
	RenderMeshData mesh{ MakeGridMesh(64, 64, /*amplitude*/ 2.0f) };
	BuildMeshlets(mesh);
	ASSERT_FALSE(mesh.meshletHierarchy.empty());
	using namespace meshlet_hierarchy;
	auto* nodes{ reinterpret_cast<MeshletHierarchyNode*>(mesh.meshletHierarchy.data() + NodesWordOffset(mesh.meshletHierarchy[0])) };
	nodes[0].maxParentError = 0.0f; // 最初の木の根(内部ノード)の誤差を子より小さくする
	const zen::test::TempDirectory scratch{ "ZenMeshletHierarchyBroken" };
	const std::filesystem::path file{ scratch / "broken.znasset" };
	MeshWriteOptions options{};
	options.enableStreaming = false;
	ASSERT_TRUE(WriteMeshAssetFile(file.u8string().c_str(), Guid::Generate(), mesh, options));
	// ロード中のエラーのログを捕まえる(テストの間だけ受け口を差し替える)。
	struct Captured { uint32_t hierarchyErrors{ 0 }; };
	Captured captured{};
	Logger::SetStructuredSink([](const LogCategoryBase&, const LogLevel level, const Utf8StringView message,
		const FormatFieldView*, size_t, void* context) noexcept
	{
		const std::u8string_view text{ message.data(), message.size() };
		if (level == LogLevel::Error && text.find(u8"階層カリングの木") != std::u8string_view::npos)
		{
			++static_cast<Captured*>(context)->hierarchyErrors;
		}
	}, &captured);
	LoadedRenderMesh loaded{};
	const bool read{ ReadMeshAssetFile(file.u8string().c_str(), loaded) };
	Logger::Flush();
	Logger::SetStructuredSink(nullptr);
	ASSERT_TRUE(read) << "木が壊れていてもメッシュは読める";
	EXPECT_TRUE(loaded.view.meshletHierarchy.empty()) << "壊れた木を受け入れた";
	EXPECT_EQ(captured.hierarchyErrors, 1u) << "壊れた木のエラーのログが出ていない";
	EXPECT_EQ(loaded.view.meshlets.size(), mesh.meshlets.size());
}

// 木は product の bulk で往復する(非ページ化は一致、ページ化はクラスタの振り直しに合わせてメンバーの番号が変わる)。
TEST(MeshletCookTest, HierarchyRoundTripsThroughAssetFile)
{
	RenderMeshData mesh{ MakeGridMesh(128, 128, /*amplitude*/ 2.0f) };
	BuildMeshlets(mesh);
	ASSERT_FALSE(mesh.meshletHierarchy.empty());
	const zen::test::TempDirectory scratch{ "ZenMeshletHierarchyRoundTrip" };
	{
		const std::filesystem::path file{ scratch / "flat.znasset" };
		MeshWriteOptions flatOptions{};
		flatOptions.enableStreaming = false;
		ASSERT_TRUE(WriteMeshAssetFile(file.u8string().c_str(), Guid::Generate(), mesh, flatOptions));
		LoadedRenderMesh loaded{};
		ASSERT_TRUE(ReadMeshAssetFile(file.u8string().c_str(), loaded));
		ASSERT_FALSE(loaded.view.streaming.paged) << "前提: ページ化していない";
		EXPECT_EQ(std::vector<uint32_t>(loaded.view.meshletHierarchy.begin(), loaded.view.meshletHierarchy.end()), mesh.meshletHierarchy);
		// 描画の CPU bulk を解放すると木も消え、読み直したものを引き継ぐと戻る(evict / adopt)。
		loaded.EvictRenderBulk();
		EXPECT_TRUE(loaded.view.meshletHierarchy.empty());
		LoadedRenderMesh fresh{};
		ASSERT_TRUE(ReadMeshAssetFile(file.u8string().c_str(), fresh));
		loaded.AdoptRenderBulkFrom(fresh);
		EXPECT_EQ(std::vector<uint32_t>(loaded.view.meshletHierarchy.begin(), loaded.view.meshletHierarchy.end()), mesh.meshletHierarchy);
	}
	{
		const std::filesystem::path file{ scratch / "paged.znasset" };
		std::string error;
		MeshWriteOptions writeOptions{};
		writeOptions.enableStreaming = true;
		writeOptions.streamingRootBudgetBytes = 8u * 1024u;
		writeOptions.outError = &error;
		ASSERT_TRUE(WriteMeshAssetFile(file.u8string().c_str(), Guid::Generate(), mesh, writeOptions)) << error;
		LoadedRenderMesh loaded{};
		ASSERT_TRUE(ReadMeshAssetFile(file.u8string().c_str(), loaded));
		ASSERT_TRUE(loaded.view.streaming.paged) << "前提: ページ化された";
		const std::vector<uint32_t> paged(loaded.view.meshletHierarchy.begin(), loaded.view.meshletHierarchy.end());
		ASSERT_EQ(paged.size(), mesh.meshletHierarchy.size()) << "ページ化で木が落ちた";
		EXPECT_TRUE(ValidateMeshletHierarchy(Span<const uint32_t>{ paged.data(), paged.size() }, loaded.view.streaming.clusterCount));
		// メンバー以外(ヘッダ・段の表・ノード)は同じ。メンバーは振り直し後の番号 = 元の番号と 1:1。
		const uint32_t membersOffset{ meshlet_hierarchy::NodesWordOffset(paged[0]) + paged[1] * meshlet_hierarchy::kNodeWords };
		EXPECT_TRUE(std::equal(paged.begin(), paged.begin() + membersOffset, mesh.meshletHierarchy.begin()));
		MeshStreamingLayout layout{};
		MeshStreamingBuildOptions layoutOptions{};
		layoutOptions.rootBudgetBytes = 8u * 1024u;
		ASSERT_TRUE(BuildMeshStreamingLayout(mesh, layoutOptions, layout));
		for (size_t i = membersOffset; i < paged.size(); ++i)
		{
			ASSERT_LT(paged[i], layout.sourceClusterOf.size());
			EXPECT_EQ(layout.sourceClusterOf[paged[i]], mesh.meshletHierarchy[i]) << "メンバー " << (i - membersOffset);
		}
	}
}

// cook の診断の段ごとの表(MeshletCookQuality.md §12)が cook の出力と整合する(合否あり)。
// - 診断を渡しても出力(クラスタ・cullInfo・index・グループ・木)はバイト一致(診断は足し込むだけ)。
// - 段ごとの発行クラスタ数・三角形・一意頂点・ヒストグラム・停止理由 = 出力のクラスタ(段 = 作ったグループの段 + 1、LOD0 = 0)から数え直した値。
// - Σ 発行クラスタ = クラスタ数、段 0 = LOD0 の数、クラスタ数 − Σ 親が付いたクラスタ = 根の数、Σ 親を作れたグループ = dagGroups の数。
// - 段ごとの恒等式: 入力クラスタ = 親付き + 持ち越し + 単独、グループ = 進んだ + 持ち越した(3 理由)、誤差の内訳の和 = 進んだグループ、
//   目標 = Σ floor(入力 / 2)(通常の経路: 2 × 目標 ≤ 入力 ≤ 2 × 目標 + 試みたグループ)、誤差の最大 ≤ 和 ≤ 最大 × 進んだグループ、
//   持ち越したクラスタ ≤ 持ち越した三角形 ≤ 入力三角形 + 3 × 小さすぎたグループ、発行三角形 ≤ 最終三角形 ≤ 発行 + 持ち越し、
//   部品を消した / sloppy を採用したグループの有無 = 削除後 < 簡約後 / 最終 < 削除後。
// - LOD 球の肥大の 2 本のヒストグラム: 合計 = 進んだグループ、箱の下端 × 件数 ≤ 比の和 ≤ 上端 × 件数、和は出力(グループ球・子の LOD 球・
//   メンバーの頂点の AABB)から数え直した値と量子化後の広げ直しの差の範囲で一致、「グループ球 ÷ 子球」は比 < 1 の箱に入らない
//   (親球が子球を包む単調性。丸めで 1 ulp 下回る余地は §12.4 = この決定的な入力では出ない)。
// 2 サブメッシュの格子(サブメッシュ境界の Lock が出る)と継ぎ目だらけの格子(継ぎ目の位置 seamPositions が数えられる。固定ではない =
// MeshletBoundaryPricing.md D13-1)の両方で見る。
// 足し込みを 1 か所落とす(例: 持ち越しを数えない・目標や誤差の和を足さない・ヒストグラムの箱がずれる・比を定数にする)と
// どれかの等式か範囲が落ちる。読み取り専用の欄(uniquePositions の内訳)は 0 でないことと包含関係だけ。
TEST(MeshletCookTest, DagLevelDiagnosticsMatchCookOutput)
{
	struct Case final
	{
		const char* name;
		RenderMeshData source;
		bool expectSubmeshLock;
		bool expectSeamPositions;
	};
	const Case cases[]{
		{ "grid", MakeGridMesh(64, 64, 1.5f), false, false }, // 全体 DAG はサブメッシュ境界を固定しない(MeshletMultiMaterialClusters.md K1)
		{ "faceted", MakeFacetedGrid(64, 24.0f, /*uniqueUvPerFace*/ true), false, true },
	};
	using Level = MeshletBuildLevelDiagnostics;
	for (const Case& c : cases)
	{
		SCOPED_TRACE(c.name);
		RenderMeshData plain{ c.source };
		BuildMeshlets(plain);
		RenderMeshData mesh{ c.source };
		MeshletBuildDiagnostics diag{};
		MeshletBuildOptions options{};
		options.diagnostics = &diag;
		BuildMeshlets(mesh, options);

		// 診断は出力を変えない。
		ASSERT_EQ(mesh.meshlets.size(), plain.meshlets.size());
		EXPECT_EQ(0, std::memcmp(mesh.meshlets.data(), plain.meshlets.data(), mesh.meshlets.size() * sizeof(StaticMeshMeshlet)));
		ASSERT_EQ(mesh.meshletCullInfo.size(), plain.meshletCullInfo.size());
		EXPECT_EQ(0, std::memcmp(mesh.meshletCullInfo.data(), plain.meshletCullInfo.data(), mesh.meshletCullInfo.size() * sizeof(MeshletCullInfo)));
		EXPECT_EQ(mesh.meshletVertices, plain.meshletVertices);
		EXPECT_EQ(mesh.meshletTriangles, plain.meshletTriangles);
		EXPECT_EQ(mesh.meshletHierarchy, plain.meshletHierarchy);
		ASSERT_EQ(mesh.dagGroups.size(), plain.dagGroups.size());
		for (size_t g = 0; g < mesh.dagGroups.size(); ++g)
		{
			EXPECT_EQ(mesh.dagGroups[g].level, plain.dagGroups[g].level);
			EXPECT_EQ(mesh.dagGroups[g].members, plain.dagGroups[g].members);
			EXPECT_EQ(mesh.dagGroups[g].generated, plain.dagGroups[g].generated);
		}
		ASSERT_FALSE(mesh.dagGroups.empty()) << "前提: DAG が積まれている";
		ASSERT_EQ(mesh.meshletChildGroup.size(), mesh.meshlets.size());
		ASSERT_FALSE(mesh.meshletLods.empty());
		ASSERT_FALSE(diag.levels.empty()) << "診断の表が空";

		// 出力のクラスタとグループから段ごとの期待値を数え直す。
		std::vector<Level> expected(diag.levels.size());
		uint32_t maxLevel{ 0 };
		for (size_t m = 0; m < mesh.meshlets.size(); ++m)
		{
			const uint32_t childGroup{ mesh.meshletChildGroup[m] };
			const uint32_t level{ childGroup == kNoMeshletDagGroup ? 0u : mesh.dagGroups[childGroup].level + 1u };
			ASSERT_LT(level, expected.size()) << "出力の段 " << level << " の行が診断の表に無い";
			maxLevel = std::max(maxLevel, level);
			Level& row{ expected[level] };
			const uint32_t triangles{ TriCountOf(mesh.meshlets[m]) };
			const uint32_t vertices{ VertexCountOf(mesh.meshlets[m]) };
			++row.clusters;
			row.unfilledSlots += kMeshletMaxTriangles - triangles;
			row.clusterRadiusSum += static_cast<double>(mesh.meshlets[m].radius);
			row.emittedTriangles += triangles;
			row.emittedVertices += vertices;
			++row.triangleHistogram[std::min(triangles / Level::kHistogramBinWidth, Level::kHistogramBins - 1u)];
			++row.vertexHistogram[std::min(vertices / Level::kHistogramBinWidth, Level::kHistogramBins - 1u)];
			if (triangles >= Level::kTriangleBoundMinTriangles)
			{
				++row.clustersTriangleBound;
			}
			else if (vertices >= Level::kVertexBoundMinVertices)
			{
				++row.clustersVertexBound;
			}
			else
			{
				++row.clustersPartial;
			}
		}
		for (const MeshletDagGroup& group : mesh.dagGroups)
		{
			ASSERT_LT(group.level + 1u, expected.size());
			Level& row{ expected[group.level + 1u] };
			++row.groupsProgressed;
			row.clustersParented += group.members.size();
			// LOD 球の比を出力から数え直す(量子化後に広げ直した球なので cook 中の値とは僅かに違う = 和を幅つきで比べる)。
			float maxChildRadius{ 0.0f };
			float boxMin[3]{ FLT_MAX, FLT_MAX, FLT_MAX };
			float boxMax[3]{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
			for (const uint32_t member : group.members)
			{
				maxChildRadius = std::max(maxChildRadius, mesh.meshletCullInfo[member].lodRadius);
				const StaticMeshMeshlet& meshlet{ mesh.meshlets[member] };
				for (uint32_t v = 0; v < VertexCountOf(meshlet); ++v)
				{
					const float* const p{ mesh.vertices[mesh.meshletVertices[meshlet.vertexOffset + v]].position };
					for (uint32_t k = 0; k < 3; ++k)
					{
						boxMin[k] = std::min(boxMin[k], p[k]);
						boxMax[k] = std::max(boxMax[k], p[k]);
					}
				}
			}
			ASSERT_GT(maxChildRadius, 0.0f);
			const float halfDiagonal{ 0.5f * std::sqrt((boxMax[0] - boxMin[0]) * (boxMax[0] - boxMin[0])
				+ (boxMax[1] - boxMin[1]) * (boxMax[1] - boxMin[1]) + (boxMax[2] - boxMin[2]) * (boxMax[2] - boxMin[2])) };
			ASSERT_GT(halfDiagonal, 0.0f);
			row.lodSphereToChildSum += static_cast<double>(group.radius / maxChildRadius);
			row.lodSphereToExtentSum += static_cast<double>(group.radius / halfDiagonal);
		}
		uint64_t clustersTotal{ 0 }, parentedTotal{ 0 }, progressedTotal{ 0 };
		float stepErrorMaxOverall{ 0.0f };
		for (size_t L = 0; L < diag.levels.size(); ++L)
		{
			SCOPED_TRACE(::testing::Message() << "level " << L);
			const Level& a{ diag.levels[L] };
			const Level& e{ expected[L] };
			EXPECT_EQ(a.clusters, e.clusters);
			EXPECT_EQ(a.emittedTriangles, e.emittedTriangles);
			EXPECT_EQ(a.emittedVertices, e.emittedVertices);
			for (uint32_t b = 0; b < Level::kHistogramBins; ++b)
			{
				EXPECT_EQ(a.triangleHistogram[b], e.triangleHistogram[b]) << "三角形のヒストグラムの箱 " << b;
				EXPECT_EQ(a.vertexHistogram[b], e.vertexHistogram[b]) << "一意頂点のヒストグラムの箱 " << b;
			}
			EXPECT_EQ(a.clustersTriangleBound, e.clustersTriangleBound);
			EXPECT_EQ(a.clustersVertexBound, e.clustersVertexBound);
			EXPECT_EQ(a.clustersPartial, e.clustersPartial);
			// クラスタ化の呼び出しごとの表(§14): 箱の和 = 段の発行・端数、下限 ≤ 発行、段 0 の呼び出し = サブメッシュ数。
			uint64_t callClusters{ 0 }, callPartial{ 0 }, callLowerBound{ 0 }, calls{ 0 };
			for (uint32_t b = 0; b < Level::kEmitCallSizeBins; ++b)
			{
				callClusters += a.clustersBySize[b];
				callPartial += a.clustersPartialBySize[b];
				callLowerBound += a.clustersLowerBoundBySize[b];
				calls += a.emitCallsBySize[b];
				EXPECT_LE(a.clustersLowerBoundBySize[b], a.clustersBySize[b]) << "箱 " << b;
				EXPECT_LE(a.emitCallsBySize[b], a.clustersLowerBoundBySize[b]) << "箱 " << b;
			}
			EXPECT_EQ(callClusters, a.clusters);
			EXPECT_EQ(callPartial, a.clustersPartial);
			// 未充填のスロット: 出力から数え直した総和と一致し、出どころの和 = 総和。カリング球の半径の和は発行時の値(出力は量子化に合わせて
			// 球を作り直す FinalizeMeshletBoundsForQuantization の後)なので ±5% で比べる。
			EXPECT_EQ(a.unfilledSlots, e.unfilledSlots);
			EXPECT_EQ(a.unfilledSlots, a.unfilledSmallInput + a.unfilledVertexBound + a.unfilledSmallParts + a.unfilledRounding + a.unfilledCut);
			EXPECT_LE(a.unfilledSmallInputSameMaterial, a.unfilledSmallInput);
			EXPECT_LE(a.clusterRadiusSum, e.clusterRadiusSum * 1.05);
			EXPECT_GE(a.clusterRadiusSum, e.clusterRadiusSum * 0.95);
			EXPECT_EQ(callLowerBound > 0, a.clusters > 0);
			if (L == 0)
			{
				EXPECT_EQ(calls, mesh.subMeshes.size());
			}
			else
			{
				EXPECT_GE(calls, a.groupsProgressed);
				EXPECT_LE(calls, a.groupsProgressed + a.groupsCarriedEmptyEmit);
			}
			EXPECT_EQ(a.groupsProgressed, e.groupsProgressed);
			EXPECT_EQ(a.clustersParented, e.clustersParented);
			EXPECT_EQ(a.groups, a.groupsProgressed + a.groupsCarriedTooSmall + a.groupsCarriedNoProgress + a.groupsCarriedEmptyEmit);
			EXPECT_EQ(a.inputClusters, a.clustersParented + a.clustersCarried + a.clustersUngroupable);
			EXPECT_EQ(a.groupsProgressed,
				a.stepErrorFromSimplify + a.stepErrorFromSloppy + a.stepErrorEdgeCapped + a.stepErrorFromPrune + a.stepErrorFromDiscontinuity
					+ a.stepErrorFromCoverage + a.stepErrorOther);
			// LOD 球の肥大のヒストグラム: 親を作れたグループを 1 つずつ 1 箱に入れる(持ち越しは入れない)。
			// 「グループ球 ÷ 子球」は親球が子球を包む(meshopt_computeSphereBounds に子の半径を渡す)ので比 ≥ 1 = 箱 0(< 1)は空。
			static_assert(Level::kLodSphereRatioLowerEdges[0] == 0.0f && Level::kLodSphereRatioLowerEdges[1] == 1.0f, "箱 0 = 比 < 1 の前提");
			uint64_t lodSphereToChildTotal{ 0 }, lodSphereToExtentTotal{ 0 };
			for (uint32_t b = 0; b < Level::kLodSphereRatioBins; ++b)
			{
				lodSphereToChildTotal += a.lodSphereToChildHistogram[b];
				lodSphereToExtentTotal += a.lodSphereToExtentHistogram[b];
			}
			EXPECT_EQ(lodSphereToChildTotal, a.groupsProgressed) << "LOD 球 ÷ 子球のヒストグラムの合計が親を作れたグループ数と合わない";
			EXPECT_EQ(lodSphereToExtentTotal, a.groupsProgressed) << "LOD 球 ÷ 広がりのヒストグラムの合計が親を作れたグループ数と合わない";
			EXPECT_EQ(a.lodSphereToChildHistogram[0], 0u) << "グループ球の半径が子の LOD 球の最大半径より小さいグループがある(親球が子球を包んでいない)";
			// 比の和は箱の範囲に収まり(箱を間違えると落ちる)、出力から数え直した和と量子化後の広げ直しの差の範囲で一致する(比を定数にすると落ちる)。
			const auto checkRatioSum = [&](const char* name, const uint64_t* histogram, const double sum, const uint64_t degenerate, const double recomputed)
			{
				// 退化(+∞)の比は箱 5+ に入り、和には入らない。合成の格子(半径 0 の子球・大きさ 0 のグループは無い)では 0 件。
				const uint64_t lastBin{ histogram[Level::kLodSphereRatioBins - 1] };
				EXPECT_LE(degenerate, lastBin) << name << ": 退化の件数が箱 5+ の件数より多い";
				EXPECT_EQ(degenerate, 0u) << name << ": 合成の格子で比が +∞ になった";
				double lower{ 0.0 }, upper{ 0.0 };
				for (uint32_t b = 0; b + 1 < Level::kLodSphereRatioBins; ++b)
				{
					lower += static_cast<double>(histogram[b]) * static_cast<double>(Level::kLodSphereRatioLowerEdges[b]);
					upper += static_cast<double>(histogram[b]) * static_cast<double>(Level::kLodSphereRatioLowerEdges[b + 1]);
				}
				// 最後の箱(5+)は上端が無い: 件数があれば上端の検査は掛けない(0 × ∞ = NaN を作らない)。下端は退化の分を除く。
				lower += static_cast<double>(lastBin - std::min(degenerate, lastBin))
					* static_cast<double>(Level::kLodSphereRatioLowerEdges[Level::kLodSphereRatioBins - 1]);
				EXPECT_GE(sum, lower * (1.0 - 1.0e-6)) << name << ": 比の和が箱の下端の和より小さい";
				if (lastBin == 0)
				{
					EXPECT_LE(sum, upper * (1.0 + 1.0e-6)) << name << ": 比の和が箱の上端の和より大きい";
				}
				EXPECT_NEAR(sum, recomputed, std::max(1.0e-6, recomputed * 0.05)) << name << ": 出力から数え直した比の和と合わない";
			};
			checkRatioSum("r/child", a.lodSphereToChildHistogram, a.lodSphereToChildSum, a.lodSphereToChildDegenerate, e.lodSphereToChildSum);
			checkRatioSum("r/extent", a.lodSphereToExtentHistogram, a.lodSphereToExtentSum, a.lodSphereToExtentDegenerate, e.lodSphereToExtentSum);
			EXPECT_GE(a.uniquePositions, a.lockedSubmeshBorder + a.lockedGroupBorder);
			EXPECT_LE(a.seamPositions, a.uniquePositions); // 継ぎ目は Lock の内訳とは独立(重なりうる)
			EXPECT_LE(a.targetTriangles, a.inputTriangles);
			EXPECT_LE(a.simplifiedTriangles, a.inputTriangles);
			EXPECT_LE(a.prunedTriangles, a.simplifiedTriangles);
			EXPECT_LE(a.finalTriangles, a.prunedTriangles);
			// 通常の経路の目標 = グループごとに floor(入力 / 2)(三角形 4 枚以上のグループ = 簡約を試みたグループだけ)。
			const uint64_t groupsTried{ a.groupsProgressed + a.groupsCarriedNoProgress + a.groupsCarriedEmptyEmit };
			EXPECT_LE(a.targetTriangles * 2, a.inputTriangles) << "目標が入力の半分を超えている";
			EXPECT_LE(a.inputTriangles, a.targetTriangles * 2 + groupsTried) << "目標が入力の半分より小さい(目標を足していない)";
			// 持ち越した三角形: クラスタ 1 つに三角形 1 枚以上、試みたグループの分は入力三角形に含まれ、小さすぎたグループは 3 枚以下。
			EXPECT_EQ(a.carriedTriangles > 0, a.clustersCarried > 0);
			EXPECT_GE(a.carriedTriangles, a.clustersCarried);
			EXPECT_LE(a.carriedTriangles, a.inputTriangles + 3u * a.groupsCarriedTooSmall);
			// 発行した三角形 = 親を作れたグループの最終三角形の和(クラスタ化は三角形を落とさない)。最終は持ち越した分だけ多い。
			if (L > 0)
			{
				EXPECT_LE(a.emittedTriangles, a.finalTriangles) << "発行した三角形が簡約の最終より多い";
				EXPECT_LE(a.finalTriangles, a.emittedTriangles + a.carriedTriangles) << "最終の三角形が発行 + 持ち越しより多い(最終を足していない)";
			}
			EXPECT_EQ(a.groupsPruned > 0, a.prunedTriangles < a.simplifiedTriangles) << "部品を消したグループの有無が三角形の欄と合わない";
			EXPECT_LE(a.groupsPruned, groupsTried);
			EXPECT_EQ(a.groupsSloppyAdopted > 0, a.finalTriangles < a.prunedTriangles) << "sloppy を採用したグループの有無が三角形の欄と合わない";
			EXPECT_LE(a.groupsSloppyAdopted, groupsTried);
			// 段の誤差の和: 最大 ≤ 和 ≤ 最大 × 進んだグループ(和を足していなければ 0 < 最大で落ちる)。
			EXPECT_GE(a.stepErrorSum, static_cast<double>(a.stepErrorMax)) << "誤差の和が最大より小さい(和を足していない)";
			EXPECT_LE(a.stepErrorSum, static_cast<double>(a.stepErrorMax) * static_cast<double>(a.groupsProgressed) * (1.0 + 1.0e-6));
			if (L == 0)
			{
				// LOD0 の行は発行の欄だけ。
				EXPECT_EQ(a.inputClusters, 0u);
				EXPECT_EQ(a.groups, 0u);
				EXPECT_EQ(a.uniquePositions, 0u);
				EXPECT_EQ(a.inputTriangles, 0u);
			}
			else
			{
				EXPECT_GT(a.inputClusters, 0u) << "行があるのに入力クラスタが 0";
				EXPECT_GT(a.uniquePositions, 0u);
				EXPECT_EQ(a.inputTriangles > 0, groupsTried > 0) << "簡約を試みたグループがあるのに入力三角形が 0(足していない)";
			}
			EXPECT_GE(a.groupErrorMax, a.stepErrorMax) << "累積の誤差(子の最大 + 段)が段の誤差より小さい";
			stepErrorMaxOverall = std::max(stepErrorMaxOverall, a.stepErrorMax);
			clustersTotal += a.clusters;
			parentedTotal += a.clustersParented;
			progressedTotal += a.groupsProgressed;
		}
		EXPECT_GT(stepErrorMaxOverall, 0.0f) << "起伏のある格子なのに段の誤差が全部 0(誤差を数えていない)";
		EXPECT_EQ(clustersTotal, mesh.meshlets.size());
		EXPECT_EQ(diag.levels[0].clusters, mesh.meshletLods[0].meshletCount);
		EXPECT_EQ(progressedTotal, mesh.dagGroups.size());
		EXPECT_EQ(mesh.meshlets.size() - parentedTotal, ComputeMeshletDagMetrics(mesh).rootClusterCount)
			<< "クラスタ数 − 親が付いたクラスタ数 が根の数と合わない";
		EXPECT_EQ(diag.dagLevels, maxLevel);
		// 固定の内訳: 2 サブメッシュの格子もサブメッシュ境界は固定されない(全体 DAG。固定は従来経路だけ = WholeMeshDagRootsBelowSubmeshCount)、
		// 継ぎ目だらけの格子は継ぎ目の位置が数えられる(固定ではない)。
		// グループ境界はどちらも。sloppy の採用の有無は止まる前提を持たないので期待しない(採用の計数は上の恒等式 groupsSloppyAdopted > 0 ⇔
		// finalTriangles < prunedTriangles で守る)。
		ASSERT_GE(diag.levels.size(), 2u);
		EXPECT_GT(diag.levels[1].lockedGroupBorder, 0u);
		EXPECT_EQ(diag.levels[1].lockedSubmeshBorder > 0, c.expectSubmeshLock);
		EXPECT_EQ(diag.levels[1].seamPositions > 0, c.expectSeamPositions);
	}
}

// LOD 球の比の箱: 下端を含む対数的な刻み。有限でない比(+∞ / NaN)は最後の箱 = 退化の件数(lodSphereTo*Degenerate)と同じ集合。
TEST(MeshletCookTest, LodSphereRatioBinBoundaries)
{
	using Level = MeshletBuildLevelDiagnostics;
	constexpr uint32_t kLast{ Level::kLodSphereRatioBins - 1 };
	EXPECT_EQ(Level::LodSphereRatioBin(0.0f), 0u);
	EXPECT_EQ(Level::LodSphereRatioBin(0.999999f), 0u);
	EXPECT_EQ(Level::LodSphereRatioBin(1.0f), 1u);
	EXPECT_EQ(Level::LodSphereRatioBin(1.25f), 2u);
	EXPECT_EQ(Level::LodSphereRatioBin(1.4999f), 2u);
	EXPECT_EQ(Level::LodSphereRatioBin(1.5f), 3u);
	EXPECT_EQ(Level::LodSphereRatioBin(2.0f), 4u);
	EXPECT_EQ(Level::LodSphereRatioBin(3.0f), 5u);
	EXPECT_EQ(Level::LodSphereRatioBin(4.999f), 5u);
	EXPECT_EQ(Level::LodSphereRatioBin(5.0f), kLast);
	EXPECT_EQ(Level::LodSphereRatioBin(1.0e9f), kLast);
	EXPECT_EQ(Level::LodSphereRatioBin(std::numeric_limits<float>::infinity()), kLast) << "+∞ は最後の箱";
	EXPECT_EQ(Level::LodSphereRatioBin(std::numeric_limits<float>::quiet_NaN()), kLast) << "NaN は最後の箱(退化の件数と同じ集合)";
	EXPECT_EQ(Level::LodSphereRatioBin(-1.0f), 0u) << "負は出ないが、出ても箱 0";
}

// AccumulateMeshletBuildDiagnostics が段の表の全欄を足す(欄を足して Accumulate に足し忘れると落ちる)。
// 全バイトを同じ正の値で埋めた表を空の表へ足すと、和の欄は値そのまま・最大の欄は max(0, 値) = 値になるので、結果は入力とバイト一致する
// (段の表は 8 バイト整列の uint64 / double / float ×2 だけでパディングが無い = static_assert)。もう 1 回足すと和の欄は 2 倍、最大の欄は同じ。
TEST(MeshletCookTest, AccumulateMeshletBuildDiagnosticsCoversEveryField)
{
	using Level = MeshletBuildLevelDiagnostics;
	static_assert(sizeof(Level) % sizeof(uint64_t) == 0, "段の表はパディング無しの前提(全バイト比較)");
	// 0x3F の繰り返し: uint64 = 0x3F3F…(正)、double ≈ 4.8e-4(正の正規数)、float ≈ 0.747(正の正規数)。
	Level filled{};
	std::memset(&filled, 0x3F, sizeof(filled));
	MeshletBuildDiagnostics from{};
	from.previousBorderVertices = 7;
	from.releasedBorderVertices = 3;
	from.dagLevels = 2;
	from.vertexUpdateKeptVertices = 5;
	from.levels.assign(3, filled);
	MeshletBuildDiagnostics into{};
	AccumulateMeshletBuildDiagnostics(into, from);
	EXPECT_EQ(into.previousBorderVertices, 7u);
	EXPECT_EQ(into.releasedBorderVertices, 3u);
	EXPECT_EQ(into.dagLevels, 2u);
	EXPECT_EQ(into.vertexUpdateKeptVertices, 5u);
	ASSERT_EQ(into.levels.size(), 3u) << "段の表が足した段まで伸びていない";
	for (size_t L = 0; L < into.levels.size(); ++L)
	{
		EXPECT_EQ(0, std::memcmp(&into.levels[L], &filled, sizeof(Level))) << "段 " << L << " に足されていない欄がある";
	}
	// 2 回目: 和の欄は 2 倍、最大の欄は同じ、dagLevels は最大。
	AccumulateMeshletBuildDiagnostics(into, from);
	EXPECT_EQ(into.previousBorderVertices, 14u);
	EXPECT_EQ(into.vertexUpdateKeptVertices, 10u);
	EXPECT_EQ(into.dagLevels, 2u);
	ASSERT_EQ(into.levels.size(), 3u);
	const Level& twice{ into.levels[1] };
	EXPECT_EQ(twice.inputClusters, filled.inputClusters * 2);
	EXPECT_EQ(twice.clustersPartial, filled.clustersPartial * 2);
	EXPECT_EQ(twice.triangleHistogram[Level::kHistogramBins - 1], filled.triangleHistogram[Level::kHistogramBins - 1] * 2);
	EXPECT_EQ(twice.lodSphereToChildHistogram[Level::kLodSphereRatioBins - 1], filled.lodSphereToChildHistogram[Level::kLodSphereRatioBins - 1] * 2);
	EXPECT_DOUBLE_EQ(twice.stepErrorSum, filled.stepErrorSum * 2.0);
	EXPECT_DOUBLE_EQ(twice.lodSphereToExtentSum, filled.lodSphereToExtentSum * 2.0);
	EXPECT_FLOAT_EQ(twice.stepErrorMax, filled.stepErrorMax) << "最大の欄が和になっている";
	EXPECT_FLOAT_EQ(twice.groupErrorMax, filled.groupErrorMax);
	// 短い表を長い表へ足しても、足していない段は変わらない。
	MeshletBuildDiagnostics shorter{};
	shorter.levels.assign(1, filled);
	AccumulateMeshletBuildDiagnostics(into, shorter);
	ASSERT_EQ(into.levels.size(), 3u);
	EXPECT_EQ(into.levels[0].inputClusters, filled.inputClusters * 3);
	EXPECT_EQ(into.levels[2].inputClusters, filled.inputClusters * 2);
}

// 段ごとのクラスタ分割の切り替え(MeshletCookQuality.md §14): lod0ClusterPartitioning が LOD0 だけを、clusterPartitioning が親の段を決める。
// 「親の段だけ Spatial」の LOD0 は Greedy の LOD0 とバイト一致、「LOD0 だけ Spatial」の LOD0 は Spatial の LOD0 と一致し、親の段は相手の方式と違う。
// spatialMinTriangles / spatialFillWeight は meshopt_buildMeshletsSpatial に届く(LOD0 の分割が変わる)。どの変種もクラスタの上限を守る。
TEST(MeshletCookTest, ClusterPartitioningPerLevelOptionsReachClusterizer)
{
	const RenderMeshData source{ MakeGridMesh(64, 64, 1.5f) };
	const auto build = [&](const MeshletClusterPartitioning parents, const MeshletClusterPartitioning lod0, const uint32_t minTriangles, const float fill)
	{
		RenderMeshData mesh{ source };
		MeshletBuildOptions options{};
		options.clusterPartitioning = parents;
		options.lod0ClusterPartitioning = lod0;
		options.spatialMinTriangles = minTriangles;
		options.spatialFillWeight = fill;
		BuildMeshlets(mesh, options);
		return mesh;
	};
	using P = MeshletClusterPartitioning;
	const RenderMeshData greedy{ build(P::Greedy, P::Default, 0, -1.0f) };
	const RenderMeshData spatial{ build(P::Spatial, P::Default, 0, -1.0f) };
	const RenderMeshData parentsSpatial{ build(P::Spatial, P::Greedy, 0, -1.0f) };
	const RenderMeshData lod0Spatial{ build(P::Greedy, P::Spatial, 0, -1.0f) };
	const RenderMeshData spatialLooseFill{ build(P::Spatial, P::Default, 32, 0.0f) };
	const auto lod0Bytes = [](const RenderMeshData& mesh)
	{
		const uint32_t count{ mesh.meshletLods.empty() ? 0u : mesh.meshletLods.front().meshletCount };
		std::vector<std::array<uint32_t, 3>> triangles{};
		for (uint32_t m = 0; m < count; ++m)
		{
			for (const std::array<uint32_t, 3>& t : ExpandTriangles(mesh, mesh.meshlets[m]))
			{
				triangles.push_back(t);
			}
			triangles.push_back({ ~0u, ~0u, ~0u }); // クラスタの区切り
		}
		return triangles;
	};
	const auto parentBytes = [](const RenderMeshData& mesh)
	{
		const uint32_t count{ mesh.meshletLods.empty() ? 0u : mesh.meshletLods.front().meshletCount };
		std::vector<uint32_t> counts{};
		for (size_t m = count; m < mesh.meshlets.size(); ++m)
		{
			counts.push_back(mesh.meshlets[m].counts);
		}
		return counts;
	};
	ASSERT_NE(lod0Bytes(greedy), lod0Bytes(spatial)) << "前提: この格子で Greedy と Spatial の LOD0 が違う";
	EXPECT_EQ(lod0Bytes(parentsSpatial), lod0Bytes(greedy));
	EXPECT_EQ(lod0Bytes(lod0Spatial), lod0Bytes(spatial));
	EXPECT_NE(lod0Bytes(spatialLooseFill), lod0Bytes(spatial)) << "min_triangles / fill_weight が分割に届いていない";
	// 親の段: LOD0 が同じでも親の方式が違えば親の段のクラスタが変わる(parentsSpatial と greedy は LOD0 が同じ)。
	EXPECT_NE(parentBytes(parentsSpatial), parentBytes(greedy));
	for (const RenderMeshData* mesh : { &greedy, &spatial, &parentsSpatial, &lod0Spatial, &spatialLooseFill })
	{
		for (const StaticMeshMeshlet& meshlet : mesh->meshlets)
		{
			EXPECT_GT(TriCountOf(meshlet), 0u);
			EXPECT_LE(TriCountOf(meshlet), kMeshletMaxTriangles);
			EXPECT_LE(VertexCountOf(meshlet), kMeshletMaxVertices);
		}
	}
}

// 充填を考える空間分割(FillAware。MeshletCookQuality.md §14.3): LOD0 は入力の三角形をちょうど 1 回ずつ含み(巡回順を保つ)、全段でクラスタの上限
// (三角形 128・頂点 128 = index で数える)を守り、材質(サブメッシュ)をまたがない。格子(1 サブメッシュ 4,096 三角形・頂点に余裕あり)では
// LOD0 のクラスタ数が下限(ceil(三角形 / 128) = 32 / サブメッシュ)に一致する。面ごとに頂点を分けた入力(継ぎ目の複製 = 3 頂点 / 三角形)は頂点で
// 止まる(1 クラスタ 42 枚 = 126 頂点)。その詰め方の数(ceil(三角形 / 42))からの超過は 2.5 割以内。DAG は積まれ、グループの外周は親と子で一致する(ひび割れなし)。
// §114.12: クラスタの頂点の上限(maxClusterVertices・印 MV<n>)と三角形の上限(maxClusterTriangles・印 MT<n>)。面ごとに UV を分けた格子(頂点 ≈ 三角形 × 3)は
// 128 頂点では三角形 42 枚で閉じる。255 にすると 128 枚まで入り、上限を超えず、ローカル index はヘッダの頂点数の内側。100 枚に絞ると三角形 ≤ 100。
// §116.6: 資産の設定 LOD0 Keep Ratio(MeshletBuildOptions::lod0KeepRatio)で、最も細かい段が元の三角形の一部になる。1(既定)は元のまま。
TEST(MeshletCookTest, Lod0KeepRatioReducesFinestLevelTriangles)
{
	const auto finestTriangles = [](const RenderMeshData& m) {
		uint32_t n{ 0 };
		const StaticMeshMeshletLod& lod{ m.meshletLods[0] };
		for (uint32_t i = 0; i < lod.meshletCount; ++i)
		{
			n += TriCountOf(m.meshlets[lod.meshletOffset + i]);
		}
		return n;
	};
	RenderMeshData full{ MakeFacetedGrid(64, 0.0f, /*uniqueUvPerFace*/ false) };
	const uint32_t sourceTriangles{ static_cast<uint32_t>(full.indices.size() / 3) };
	BuildMeshlets(full, MeshletBuildOptions{});
	ASSERT_FALSE(full.meshletLods.empty());
	EXPECT_EQ(finestTriangles(full), sourceTriangles);

	RenderMeshData kept{ MakeFacetedGrid(64, 0.0f, /*uniqueUvPerFace*/ false) };
	MeshletBuildOptions options{};
	options.lod0KeepRatio = 0.5f;
	BuildMeshlets(kept, options);
	ASSERT_FALSE(kept.meshletLods.empty());
	EXPECT_LE(finestTriangles(kept), sourceTriangles * 55u / 100u);
	EXPECT_GE(finestTriangles(kept), sourceTriangles * 35u / 100u);
	// 落とした三角形はどこにも残らない = DAG 全体(全段のクラスタ)も小さくなる。
	EXPECT_LT(kept.meshlets.size(), full.meshlets.size());
}

TEST(MeshletCookTest, ClusterVertexAndTriangleCapsAreHonoredAndRaiseFill)
{
	struct Case final
	{
		const char* variant;
		uint32_t maxVertices;
		uint32_t maxTriangles;
	};
	const Case cases[]{ { "", 128, 128 }, { "MV255", 255, 128 }, { "MV200+MT100", 200, 100 } };
	uint32_t clustersDefault{ 0 };
	for (const Case& c : cases)
	{
		SCOPED_TRACE(c.variant);
		RenderMeshData mesh{ MakeFacetedGrid(64, 64.0f, /*uniqueUvPerFace*/ true) };
		MeshletBuildOptions options{};
		ASSERT_TRUE(ApplyMeshletBuildVariant(options, c.variant));
		EXPECT_EQ(options.maxClusterVertices, c.maxVertices);
		EXPECT_EQ(options.maxClusterTriangles, c.maxTriangles);
		BuildMeshlets(mesh, options);
		ASSERT_FALSE(mesh.meshletLods.empty());
		uint32_t over128{ 0 };
		for (const StaticMeshMeshlet& meshlet : mesh.meshlets)
		{
			EXPECT_GT(TriCountOf(meshlet), 0u);
			EXPECT_LE(TriCountOf(meshlet), c.maxTriangles);
			EXPECT_LE(VertexCountOf(meshlet), c.maxVertices);
			EXPECT_LE(VertexCountOf(meshlet), kMeshletMaxVerticesLimit);
			over128 += VertexCountOf(meshlet) > 128u ? 1u : 0u;
			for (uint32_t t = 0; t < TriCountOf(meshlet); ++t)
			{
				const uint32_t packed{ mesh.meshletTriangles[meshlet.triangleOffset + t] };
				EXPECT_LT(packed & 0xFF, VertexCountOf(meshlet));
				EXPECT_LT((packed >> 8) & 0xFF, VertexCountOf(meshlet));
				EXPECT_LT((packed >> 16) & 0xFF, VertexCountOf(meshlet));
			}
		}
		// LOD0 は入力の三角形を全部 1 回ずつ含む。
		std::multiset<std::array<uint32_t, 3>> expected{}, actual{};
		for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
		{
			expected.insert(RotateMinFirst({ mesh.indices[i], mesh.indices[i + 1], mesh.indices[i + 2] }));
		}
		for (uint32_t m = 0; m < mesh.meshletLods.front().meshletCount; ++m)
		{
			for (const std::array<uint32_t, 3>& t : ExpandTriangles(mesh, mesh.meshlets[m]))
			{
				actual.insert(RotateMinFirst(t));
			}
		}
		EXPECT_EQ(expected, actual);
		if (c.maxVertices == 128)
		{
			clustersDefault = static_cast<uint32_t>(mesh.meshlets.size());
			EXPECT_EQ(over128, 0u);
		}
		else if (c.maxVertices == 255)
		{
			EXPECT_GT(over128, 0u) << "255 頂点の上限で 128 を超えるクラスタが 1 つも無い";
			EXPECT_LT(mesh.meshlets.size(), clustersDefault) << "頂点の上限を上げてもクラスタが減らない";
		}
	}
}

TEST(MeshletCookTest, FillAwareClustersCoverInputRespectLimitsAndReachLowerBound)
{
	struct Case final
	{
		const char* name;
		RenderMeshData source;
	};
	const Case cases[]{
		{ "grid", MakeGridMesh(64, 64, 1.5f) },
		{ "faceted", MakeFacetedGrid(64, 64.0f, /*uniqueUvPerFace*/ true) },
	};
	for (const Case& c : cases)
	{
		SCOPED_TRACE(c.name);
		RenderMeshData mesh{ c.source };
		MeshletBuildOptions options{};
		options.clusterPartitioning = MeshletClusterPartitioning::FillAware;
		BuildMeshlets(mesh, options);
		ASSERT_FALSE(mesh.meshletLods.empty());
		const uint32_t lod0Count{ mesh.meshletLods.front().meshletCount };

		std::multiset<std::array<uint32_t, 3>> expected{};
		for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
		{
			expected.insert(RotateMinFirst({ mesh.indices[i], mesh.indices[i + 1], mesh.indices[i + 2] }));
		}
		std::multiset<std::array<uint32_t, 3>> actual{};
		for (uint32_t m = 0; m < lod0Count; ++m)
		{
			for (const std::array<uint32_t, 3>& t : ExpandTriangles(mesh, mesh.meshlets[m]))
			{
				actual.insert(RotateMinFirst(t));
			}
		}
		EXPECT_EQ(expected, actual);

		for (size_t m = 0; m < mesh.meshlets.size(); ++m)
		{
			const StaticMeshMeshlet& meshlet{ mesh.meshlets[m] };
			EXPECT_GT(TriCountOf(meshlet), 0u);
			EXPECT_LE(TriCountOf(meshlet), kMeshletMaxTriangles);
			EXPECT_LE(VertexCountOf(meshlet), kMeshletMaxVertices);
			for (uint32_t t = 0; t < TriCountOf(meshlet); ++t)
			{
				const uint32_t packed{ mesh.meshletTriangles[meshlet.triangleOffset + t] };
				EXPECT_LT(packed & 0xFF, VertexCountOf(meshlet));
				EXPECT_LT((packed >> 8) & 0xFF, VertexCountOf(meshlet));
				EXPECT_LT((packed >> 16) & 0xFF, VertexCountOf(meshlet));
			}
		}
		// LOD0 のクラスタは材質をまたがない(LOD0 はサブメッシュごとにクラスタ化 = 単一材質。MeshletMultiMaterialClusters.md K2): LOD0 のクラスタの
		// 三角形を slot ごとに集めると、その slot のサブメッシュの入力の三角形とちょうど一致する。
		std::map<uint32_t, std::multiset<std::array<uint32_t, 3>>> perSlot{};
		for (uint32_t m = 0; m < lod0Count; ++m)
		{
			ASSERT_FALSE(MeshletIsMultiMaterial(mesh.meshlets[m])) << "LOD0 のクラスタ " << m << " が多材質";
			for (const std::array<uint32_t, 3>& t : ExpandTriangles(mesh, mesh.meshlets[m]))
			{
				perSlot[SlotOf(mesh.meshlets[m])].insert(RotateMinFirst(t));
			}
		}
		std::map<uint32_t, std::multiset<std::array<uint32_t, 3>>> inputPerSlot{};
		for (const StaticMeshSubMesh& subMesh : mesh.subMeshes)
		{
			std::multiset<std::array<uint32_t, 3>>& input{ inputPerSlot[subMesh.materialSlot] };
			for (uint32_t i = 0; i + 2 < subMesh.indexCount; i += 3)
			{
				const uint32_t base{ subMesh.firstIndex + i };
				input.insert(RotateMinFirst({ mesh.indices[base], mesh.indices[base + 1], mesh.indices[base + 2] }));
			}
		}
		EXPECT_EQ(perSlot, inputPerSlot);

		// 下限との比較(サブメッシュごと)。
		uint64_t lowerBound{ 0 };
		for (const StaticMeshSubMesh& subMesh : mesh.subMeshes)
		{
			std::set<uint32_t> vertices{ mesh.indices.begin() + subMesh.firstIndex, mesh.indices.begin() + subMesh.firstIndex + subMesh.indexCount };
			const uint64_t triangles{ subMesh.indexCount / 3u };
			lowerBound += std::max((triangles + kMeshletMaxTriangles - 1) / kMeshletMaxTriangles,
				(static_cast<uint64_t>(vertices.size()) + kMeshletMaxVertices - 1) / kMeshletMaxVertices);
		}
		if (std::string_view{ c.name } == "grid")
		{
			EXPECT_EQ(lod0Count, lowerBound);
		}
		else
		{
			// 面ごとに頂点を分けた三角形は 1 クラスタに floor(128 / 3) = 42 枚まで(頂点で止まる)。
			const uint64_t faceted{ (mesh.indices.size() / 3 + 41) / 42 };
			EXPECT_GE(static_cast<uint64_t>(lod0Count), lowerBound);
			// 二分割の見積もりは節の頂点の密度で 1 クラスタの枚数を見る(面ごとの頂点と共有の頂点が混ざる節では 42 枚より多く見積もる)ので、
			// 42 枚詰めには届かない(2026-10-13 の実装で 234 / 196)。浪費の上限として 1.25 倍を見る。
			EXPECT_LE(static_cast<double>(lod0Count), static_cast<double>(faceted) * 1.25) << "下限 " << lowerBound << " / 42 枚詰め " << faceted;
		}
		EXPECT_FALSE(mesh.dagGroups.empty()) << "DAG が積まれていない";
		EXPECT_EQ(CountDagGroupsWithBoundaryMismatch(mesh), 0u);
	}
}

// 未充填のスロットの「同じ materialSlot の別サブメッシュがある」欄(MeshletCookQuality.md §14): 2 サブメッシュが別の slot なら 0、同じ slot なら
// 入力が 128 枚未満の分(上の段のグループの簡約結果)と一致する。
TEST(MeshletCookTest, UnfilledSlotsSameMaterialColumnFollowsMaterialSlots)
{
	for (const bool sameSlot : { false, true })
	{
		SCOPED_TRACE(sameSlot ? "same slot" : "different slots");
		RenderMeshData mesh{ MakeGridMesh(48, 48, 1.5f) };
		if (sameSlot)
		{
			mesh.subMeshes[1].materialSlot = mesh.subMeshes[0].materialSlot;
		}
		MeshletBuildDiagnostics diag{};
		MeshletBuildOptions options{};
		options.diagnostics = &diag;
		// この欄は「サブメッシュごとに別の入力でクラスタ化した」ときの診断 = 従来経路(サブメッシュごとの DAG)で見る。全体 DAG では粗い段の
		// 入力がサブメッシュをまたぐので LOD0 の行だけに立つ(MeshletMultiMaterialClusters.md K1)。
		options.wholeMeshDag = false;
		BuildMeshlets(mesh, options);
		uint64_t smallInput{ 0 }, sameMaterial{ 0 };
		for (const MeshletBuildLevelDiagnostics& level : diag.levels)
		{
			smallInput += level.unfilledSmallInput;
			sameMaterial += level.unfilledSmallInputSameMaterial;
		}
		ASSERT_GT(smallInput, 0u) << "前提: 上の段に 128 枚未満の簡約結果がある";
		EXPECT_EQ(sameMaterial, sameSlot ? smallInput : 0u);
	}
}

// 未充填のスロットの出どころ(MeshletCookQuality.md §14)を、それぞれだけが起きる入力で確かめる(LOD0 の行。Greedy)。
// 小さい入力 = 32 枚のサブメッシュ / 頂点で停止 = 面ごとに頂点を分けた格子(1 クラスタ 42 枚 = 126 頂点)/ 小さい部品 = 離れた 3×3 の格子 20 個 /
// 128 の倍数でない分 = 200 枚の格子(128 + 72 = 未充填 56 = 128 × 2 − 200)。
TEST(MeshletCookTest, UnfilledSlotsAreAttributedToTheirSource)
{
	using Level = MeshletBuildLevelDiagnostics;
	const auto lod0Row = [](RenderMeshData mesh)
	{
		MeshletBuildDiagnostics diag{};
		MeshletBuildOptions options{};
		options.clusterPartitioning = MeshletClusterPartitioning::Greedy;
		options.diagnostics = &diag;
		BuildMeshlets(mesh, options);
		return diag.levels.empty() ? Level{} : diag.levels.front();
	};
	const auto singleSubMesh = [](RenderMeshData mesh)
	{
		mesh.subMeshes.assign(1, StaticMeshSubMesh{ .firstIndex = 0, .indexCount = static_cast<uint32_t>(mesh.indices.size()), .materialSlot = 0 });
		return mesh;
	};
	{
		SCOPED_TRACE("small input");
		const Level row{ lod0Row(singleSubMesh(MakeGridMesh(4, 4))) };
		EXPECT_EQ(row.unfilledSlots, 128u - 32u);
		EXPECT_EQ(row.unfilledSmallInput, row.unfilledSlots);
	}
	{
		SCOPED_TRACE("vertex bound");
		const Level row{ lod0Row(MakeFacetedGrid(16, 1000.0f, /*uniqueUvPerFace*/ true)) };
		ASSERT_GT(row.unfilledSlots, 0u);
		EXPECT_EQ(row.unfilledSmallInput, 0u);
		EXPECT_GE(static_cast<double>(row.unfilledVertexBound), 0.8 * static_cast<double>(row.unfilledSlots));
		EXPECT_EQ(row.unfilledSmallParts, 0u) << "位置でつながった 1 つの部品";
	}
	{
		SCOPED_TRACE("small parts");
		RenderMeshData parts{};
		for (uint32_t p = 0; p < 20; ++p)
		{
			RenderMeshData piece{ MakeGridMesh(3, 3) };
			const uint32_t base{ static_cast<uint32_t>(parts.vertices.size()) };
			for (StaticMeshVertex v : piece.vertices)
			{
				v.position[0] += 10.0f * static_cast<float>(p);
				parts.vertices.push_back(v);
			}
			for (const uint32_t index : piece.indices)
			{
				parts.indices.push_back(base + index);
			}
		}
		parts.boundsMin = Vector3f{ 0.0f, 0.0f, 0.0f };
		parts.boundsMax = Vector3f{ 200.0f, 0.0f, 3.0f };
		const Level row{ lod0Row(singleSubMesh(parts)) };
		ASSERT_GT(row.unfilledSlots, 0u);
		EXPECT_EQ(row.unfilledSmallParts, row.unfilledSlots);
	}
	{
		SCOPED_TRACE("rounding");
		const Level row{ lod0Row(singleSubMesh(MakeGridMesh(10, 10))) };
		EXPECT_EQ(row.unfilledRounding, 128u * 2u - 200u);
		EXPECT_EQ(row.unfilledSmallInput + row.unfilledVertexBound + row.unfilledSmallParts, 0u);
	}
}

// ---- 段の誤差を元の形(LOD0)に対して測り直す(MeshletLodErrorSource::Lod0Sampled。MeshletCookQuality.md §24)----
namespace
{
	[[nodiscard]] MeshletBuildOptions Lod0SampledOptions(const float quantile, const float normalScale)
	{
		MeshletBuildOptions options{};
		options.lodErrorSource = MeshletLodErrorSource::Lod0Sampled;
		options.lodErrorLod0Quantile = quantile;
		options.lodErrorLod0NormalScale = normalScale;
		return options;
	}

	// 平らな板(位置は y = 0)に、法線だけの凹凸(高さ場 sin·sin の勾配で傾けた法線。最大の傾き tiltDegrees)を付ける(§22.2 の合成メッシュと同じ考え方)。
	[[nodiscard]] RenderMeshData MakeNormalOnlyBumpPlate(const uint32_t cells, const float tiltDegrees, const float scale)
	{
		RenderMeshData mesh{ MakeGridMesh(cells, cells, 0.0f) };
		const float slope{ std::tan(Math::DegreesToRadians(tiltDegrees)) };
		const float frequency{ Math::TwoPi / 16.0f }; // 波長 16 セル
		for (StaticMeshVertex& v : mesh.vertices)
		{
			const float dhdx{ slope * std::cos(v.position[0] * frequency) * std::sin(v.position[2] * frequency) };
			const float dhdz{ slope * std::sin(v.position[0] * frequency) * std::cos(v.position[2] * frequency) };
			const float length{ std::sqrt(dhdx * dhdx + 1.0f + dhdz * dhdz) };
			v.normal[0] = -dhdx / length;
			v.normal[1] = 1.0f / length;
			v.normal[2] = -dhdz / length;
			for (float& p : v.position)
			{
				p *= scale;
			}
		}
		mesh.boundsMin = Vector3f{ 0.0f, 0.0f, 0.0f };
		mesh.boundsMax = Vector3f{ static_cast<float>(cells) * scale, 0.0f, static_cast<float>(cells) * scale };
		return mesh;
	}

	// 段ごとに、その段に入ったクラスタの LOD0 の範囲が LOD0 の分割になっている(和 = LOD0 の三角形数・重複なし)。調べた段の数を返す。
	[[nodiscard]] uint32_t ExpectLod0RangeIsPartition(const MeshletBuildDiagnostics& diagnostics, const char* const label)
	{
		uint32_t checked{ 0 };
		for (size_t level = 1; level < diagnostics.levels.size(); ++level)
		{
			const MeshletBuildLevelDiagnostics& row{ diagnostics.levels[level] };
			if (row.lod0RangeExpectedTriangles == 0)
			{
				continue;
			}
			++checked;
			EXPECT_EQ(row.lod0RangeTriangles, row.lod0RangeExpectedTriangles) << label << ": 段 " << level << " の LOD0 の範囲の和が LOD0 の三角形数と違う";
			EXPECT_EQ(row.lod0RangeDuplicateTriangles, 0u) << label << ": 段 " << level << " の LOD0 の範囲に重複がある";
		}
		return checked;
	}
}

// 範囲の分け直し: Lod0Sampled(meshoptimizer / Hoppe / グループ 16)と属性の取り直しの経路で、段が上がっても範囲が担当の面に限られる。
TEST(MeshletCookTest, Lod0SampledRangeIsPartitionAtEveryLevel)
{
	struct Case final
	{
		const char* label;
		MeshletBuildOptions options;
	};
	std::vector<Case> cases{};
	cases.push_back({ "Lod0Sampled 最大", Lod0SampledOptions(1.0f, 0.0f) });
	cases.push_back({ "Lod0Sampled P99 + 法線", Lod0SampledOptions(0.99f, 0.5f) });
	{
		MeshletBuildOptions hoppe{ Lod0SampledOptions(1.0f, 0.5f) };
		hoppe.simplifier = MeshletSimplifier::Hoppe;
		hoppe.hoppe.quadricUpdate = HoppeQuadricUpdate::Memoryless;
		hoppe.groupTargetClusters = 16;
		cases.push_back({ "Hoppe memoryless G16 + Lod0Sampled", hoppe });
	}
	{
		MeshletBuildOptions resolve{};
		resolve.attributeResolve = MeshletAttributeResolve::Point;
		cases.push_back({ "属性の取り直し(既定の誤差)", resolve });
	}
	for (Case& c : cases)
	{
		for (const bool sphere : { false, true })
		{
			RenderMeshData mesh{ sphere ? MakeIcosphere(5) : MakeShadedGridMesh(96, 1.5f, false) };
			MeshletBuildDiagnostics diagnostics{};
			c.options.diagnostics = &diagnostics;
			BuildMeshlets(mesh, c.options);
			const std::string label{ std::string{ c.label } + (sphere ? " / 球" : " / 起伏の板") };
			EXPECT_GE(ExpectLod0RangeIsPartition(diagnostics, label.c_str()), 3u) << label << ": 調べた段が少ない";
			for (const MeshletCullInfo& info : mesh.meshletCullInfo)
			{
				if (info.parentError < FLT_MAX)
				{
					EXPECT_GE(info.parentError, info.lodError) << label << ": 誤差が単調でない";
				}
			}
		}
	}
}

// 誤差の出どころを変えても簡約の結果(頂点・クラスタ・三角形・LOD 球)は同じで、変わるのは誤差の値だけ。LOD0 の誤差は 0。決定的。
TEST(MeshletCookTest, Lod0SampledChangesOnlyLodErrorAndIsDeterministic)
{
	const RenderMeshData source{ MakeShadedGridMesh(96, 1.5f, true) };
	RenderMeshData base{ source };
	BuildMeshlets(base, MeshletBuildOptions{});
	for (const auto& [quantile, normalScale] : { std::pair{ 1.0f, 0.0f }, std::pair{ 0.99f, 0.0f }, std::pair{ 1.0f, 0.5f } })
	{
		RenderMeshData a{ source };
		RenderMeshData b{ source };
		BuildMeshlets(a, Lod0SampledOptions(quantile, normalScale));
		BuildMeshlets(b, Lod0SampledOptions(quantile, normalScale));
		ExpectSameCookOutput(a, b, "同じ入力");
		ASSERT_EQ(a.meshlets.size(), base.meshlets.size());
		EXPECT_EQ(0, std::memcmp(a.vertices.data(), base.vertices.data(), base.vertices.size() * sizeof(StaticMeshVertex)));
		EXPECT_EQ(0, std::memcmp(a.meshlets.data(), base.meshlets.data(), base.meshlets.size() * sizeof(StaticMeshMeshlet)));
		EXPECT_EQ(a.meshletVertices, base.meshletVertices);
		EXPECT_EQ(a.meshletTriangles, base.meshletTriangles);
		uint32_t differs{ 0 };
		for (size_t m = 0; m < a.meshletCullInfo.size(); ++m)
		{
			const MeshletCullInfo& x{ a.meshletCullInfo[m] };
			const MeshletCullInfo& y{ base.meshletCullInfo[m] };
			EXPECT_EQ(0, std::memcmp(x.lodCenter, y.lodCenter, sizeof(x.lodCenter))) << "LOD 球が変わった " << m;
			EXPECT_EQ(x.lodRadius, y.lodRadius) << m;
			differs += x.lodError != y.lodError ? 1u : 0u;
			if (m < a.meshletLods.front().meshletCount)
			{
				EXPECT_EQ(x.lodError, 0.0f) << "LOD0 の誤差 " << m;
			}
		}
		EXPECT_GT(differs, 0u) << "誤差の出どころが使われていない(q " << quantile << " k " << normalScale << ")";
	}
}

// 法線の項: 位置が平らで法線だけ凹凸のある板は、段 1 では形の誤差がほぼ 0 で、法線の項を入れると正の誤差になる(法線だけの細部を数える。§22.2)。
// 誤差は大きさに比例する(全体を 8 倍 = 2 の冪で float の丸めが変わらない → 同じ簡約の結果で誤差がちょうど 8 倍。§22.3)。傾きを 5° にすると小さくなる。
// 注: 板の外周(開いた縁)の角は粗い段で縁に沿って潰れて削れる(形の誤差として正しく数える)ので、形の誤差 0 は段 1 だけで見る。
TEST(MeshletCookTest, Lod0SampledNormalTermCountsNormalOnlyDetailAndScales)
{
	const auto build = [](const float tiltDegrees, const float scale, const float normalScale, RenderMeshData& mesh)
	{
		mesh = MakeNormalOnlyBumpPlate(96, tiltDegrees, scale);
		MeshletBuildDiagnostics diagnostics{};
		MeshletBuildOptions options{ Lod0SampledOptions(1.0f, normalScale) };
		options.diagnostics = &diagnostics;
		BuildMeshlets(mesh, options);
		EXPECT_FALSE(mesh.dagGroups.empty());
		return diagnostics.levels.size() > 1 ? diagnostics.levels[1].groupErrorMax : -1.0f;
	};
	RenderMeshData shapeOnly{};
	const float shapeLevel1{ build(15.0f, 1.0f, 0.0f, shapeOnly) };
	EXPECT_GE(shapeLevel1, 0.0f);
	EXPECT_LT(shapeLevel1, 1.0e-4f) << "平らな板の段 1 の形の誤差";

	RenderMeshData withNormals{};
	const float normalLevel1{ build(15.0f, 1.0f, 0.5f, withNormals) };
	EXPECT_GT(normalLevel1, 0.01f) << "法線だけの凹凸を数えていない(セル 1 m・15°。実測 0.042 = 形の誤差の 400 倍以上)";

	RenderMeshData scaled{};
	const float scaledLevel1{ build(15.0f, 8.0f, 0.5f, scaled) };
	ASSERT_EQ(scaled.meshletTriangles, withNormals.meshletTriangles) << "8 倍で簡約の結果が変わった(比べられない)";
	ASSERT_EQ(scaled.meshletCullInfo.size(), withNormals.meshletCullInfo.size());
	EXPECT_NEAR(scaledLevel1, 8.0f * normalLevel1, 1.0e-3f * 8.0f * normalLevel1) << "段 1 の誤差が大きさに比例しない";
	for (size_t m = 0; m < scaled.meshletCullInfo.size(); ++m)
	{
		const float expected{ 8.0f * withNormals.meshletCullInfo[m].lodError };
		EXPECT_NEAR(scaled.meshletCullInfo[m].lodError, expected, 1.0e-3f * expected + 1.0e-6f) << "クラスタ " << m;
	}

	RenderMeshData gentle{};
	EXPECT_LT(build(5.0f, 1.0f, 0.5f, gentle), normalLevel1) << "傾きが小さいのに誤差が小さくならない";
}

// 標本誤差(MeshletLod0SampleError)を総当たりの参照と比べる: 分位(最大 / P99 / 中央値)・法線の項・退化した三角形。BVH の枝刈り・分位の取り方・
// 退化の扱いのどれを壊しても値が合わなくなる。
namespace
{
	struct Lod0RefVec final
	{
		double x, y, z;
	};
	[[nodiscard]] Lod0RefVec RefSub(const Lod0RefVec& a, const Lod0RefVec& b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
	[[nodiscard]] double RefDot(const Lod0RefVec& a, const Lod0RefVec& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
	[[nodiscard]] Lod0RefVec RefMix(const Lod0RefVec v[3], const double w[3])
	{
		return { v[0].x * w[0] + v[1].x * w[1] + v[2].x * w[2], v[0].y * w[0] + v[1].y * w[1] + v[2].y * w[2], v[0].z * w[0] + v[1].z * w[1] + v[2].z * w[2] };
	}

	// 三角形上の最近点の重心座標(参照): 面の内側なら射影、外側(と退化)なら 3 辺の線分の最近点のうち近いもの。
	void RefClosest(const Lod0RefVec& p, const Lod0RefVec v[3], double outBary[3])
	{
		const Lod0RefVec e0{ RefSub(v[1], v[0]) }, e1{ RefSub(v[2], v[0]) }, d{ RefSub(p, v[0]) };
		const double a{ RefDot(e0, e0) }, b{ RefDot(e0, e1) }, c{ RefDot(e1, e1) }, det{ a * c - b * b };
		if (det > 1.0e-12 * a * c)
		{
			const double s{ (c * RefDot(d, e0) - b * RefDot(d, e1)) / det };
			const double t{ (a * RefDot(d, e1) - b * RefDot(d, e0)) / det };
			if (s >= 0.0 && t >= 0.0 && s + t <= 1.0)
			{
				outBary[0] = 1.0 - s - t;
				outBary[1] = s;
				outBary[2] = t;
				return;
			}
		}
		double best{ DBL_MAX };
		for (uint32_t k = 0; k < 3; ++k)
		{
			const Lod0RefVec& u{ v[k] };
			const Lod0RefVec& w{ v[(k + 1) % 3] };
			const Lod0RefVec uw{ RefSub(w, u) };
			const double length{ RefDot(uw, uw) };
			const double t{ length > 0.0 ? std::clamp(RefDot(RefSub(p, u), uw) / length, 0.0, 1.0) : 0.0 };
			const Lod0RefVec q{ u.x + uw.x * t, u.y + uw.y * t, u.z + uw.z * t };
			const double distance{ RefDot(RefSub(p, q), RefSub(p, q)) };
			if (distance < best)
			{
				best = distance;
				outBary[0] = outBary[1] = outBary[2] = 0.0;
				outBary[k] = 1.0 - t;
				outBary[(k + 1) % 3] = t;
			}
		}
	}

	[[nodiscard]] double RefMeanEdge(const Lod0RefVec v[3])
	{
		return (std::sqrt(RefDot(RefSub(v[1], v[0]), RefSub(v[1], v[0]))) + std::sqrt(RefDot(RefSub(v[2], v[1]), RefSub(v[2], v[1])))
			+ std::sqrt(RefDot(RefSub(v[0], v[2]), RefSub(v[0], v[2])))) / 3.0;
	}

	// 片方向の標本誤差の列(参照)。fromIsOutput = 標本側が出力(法線の項の尺度 = 標本の三角形の平均辺長。違えば相手の三角形の平均辺長)。
	// maxFormLength ≥ 0(§57)= 法線の項を max(距離, normalScale × maxFormLength × 角度 [rad]) の形にする(尺度は固定)。
	[[nodiscard]] std::vector<double> RefOneWay(const RenderMeshData& mesh, const std::vector<uint32_t>& from, const std::vector<uint32_t>& to,
		const double normalScale, const bool fromIsOutput, const double maxFormLength = -1.0)
	{
		const auto load = [&](const std::vector<uint32_t>& list, const size_t t, Lod0RefVec position[3], Lod0RefVec normal[3])
		{
			for (uint32_t k = 0; k < 3; ++k)
			{
				const StaticMeshVertex& vertex{ mesh.vertices[list[t * 3 + k]] };
				position[k] = { vertex.position[0], vertex.position[1], vertex.position[2] };
				normal[k] = { vertex.normal[0], vertex.normal[1], vertex.normal[2] };
			}
		};
		const double maxCos{ std::cos(static_cast<double>(Math::DegreesToRadians(75.0f))) };
		const double maxTan{ std::tan(static_cast<double>(Math::DegreesToRadians(75.0f))) };
		const double weights[7][3]{ { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 0.5, 0.5, 0 }, { 0, 0.5, 0.5 }, { 0.5, 0, 0.5 }, { 1.0 / 3, 1.0 / 3, 1.0 / 3 } };
		std::vector<double> out{};
		for (size_t f = 0; f < from.size() / 3; ++f)
		{
			Lod0RefVec fp[3], fn[3];
			load(from, f, fp, fn);
			for (const auto& w : weights)
			{
				const Lod0RefVec s{ RefMix(fp, w) };
				const Lod0RefVec sn{ RefMix(fn, w) };
				double best{ DBL_MAX };
				for (size_t t = 0; t < to.size() / 3; ++t)
				{
					Lod0RefVec tp[3], tn[3];
					load(to, t, tp, tn);
					double bary[3]{};
					RefClosest(s, tp, bary);
					const Lod0RefVec q{ RefMix(tp, bary) };
					double error{ std::sqrt(RefDot(RefSub(s, q), RefSub(s, q))) };
					if (normalScale > 0.0)
					{
						const Lod0RefVec qn{ RefMix(tn, bary) };
						const double lengths{ std::sqrt(RefDot(qn, qn) * RefDot(sn, sn)) };
						if (lengths > 1.0e-12)
						{
							const double c{ RefDot(qn, sn) / lengths };
							if (maxFormLength >= 0.0)
							{
								const double angle{ c > maxCos ? std::acos(std::min(c, 1.0)) : std::acos(maxCos) };
								error = std::max(error, normalScale * maxFormLength * angle);
							}
							else
							{
								const double tanAngle{ c > maxCos ? std::sqrt(std::max(0.0, 1.0 - c * c)) / c : maxTan };
								error += normalScale * (fromIsOutput ? RefMeanEdge(fp) : RefMeanEdge(tp)) * tanAngle;
							}
						}
					}
					best = std::min(best, error);
				}
				out.push_back(best);
			}
		}
		return out;
	}

	[[nodiscard]] double RefQuantile(std::vector<double> values, const double quantile)
	{
		std::sort(values.begin(), values.end());
		if (quantile >= 1.0)
		{
			return values.back();
		}
		const size_t rank{ static_cast<size_t>(std::ceil(quantile * static_cast<double>(values.size()))) };
		return values[std::min(values.size() - 1, std::max<size_t>(rank, 1) - 1)];
	}
}

TEST(MeshletCookTest, Lod0SampleErrorMatchesBruteForceReference)
{
	// 決定的な疑似乱数(LCG)で、波打つ面の LOD0(法線つき)と、それを粗くした近似(位置を少しずらし、法線を傾けた三角形)を作る。
	uint32_t state{ 12345u };
	const auto random = [&]()
	{
		state = state * 1664525u + 1013904223u;
		return static_cast<float>(state >> 8) / static_cast<float>(1u << 24);
	};
	RenderMeshData mesh{};
	const auto addVertex = [&](const float x, const float y, const float z, const float nx, const float ny, const float nz)
	{
		StaticMeshVertex v{};
		v.position[0] = x;
		v.position[1] = y;
		v.position[2] = z;
		const float l{ std::sqrt(nx * nx + ny * ny + nz * nz) };
		v.normal[0] = nx / l;
		v.normal[1] = ny / l;
		v.normal[2] = nz / l;
		mesh.vertices.push_back(v);
		return static_cast<uint32_t>(mesh.vertices.size() - 1);
	};
	std::vector<uint32_t> lod0{}, output{};
	const uint32_t cells{ 12 };
	for (uint32_t z = 0; z < cells; ++z)
	{
		for (uint32_t x = 0; x < cells; ++x)
		{
			uint32_t quad[4]{};
			for (uint32_t k = 0; k < 4; ++k)
			{
				const float fx{ static_cast<float>(x + (k & 1u)) }, fz{ static_cast<float>(z + (k >> 1u)) };
				quad[k] = addVertex(fx, 0.3f * std::sin(fx * 0.7f) * std::cos(fz * 0.5f), fz, random() - 0.5f, 1.0f, random() - 0.5f);
			}
			lod0.insert(lod0.end(), { quad[0], quad[2], quad[1], quad[1], quad[2], quad[3] });
		}
	}
	// 近似: 2 セルごとの粗い格子(高さ 0〜0.05・法線は上向きを少し傾けた値)と、離れた所に浮いた小さな破片(外れ値 = 最大と P99 が分かれる)。
	for (uint32_t z = 0; z < cells; z += 2)
	{
		for (uint32_t x = 0; x < cells; x += 2)
		{
			uint32_t quad[4]{};
			for (uint32_t k = 0; k < 4; ++k)
			{
				quad[k] = addVertex(static_cast<float>(x + 2u * (k & 1u)), 0.05f * random(), static_cast<float>(z + 2u * (k >> 1u)), 0.2f * (random() - 0.5f), 1.0f, 0.0f);
			}
			output.insert(output.end(), { quad[0], quad[2], quad[1], quad[1], quad[2], quad[3] });
		}
	}
	{
		const uint32_t a{ addVertex(5.0f, 3.0f, 5.0f, 0, 1, 0) }, b{ addVertex(5.3f, 3.0f, 5.0f, 0, 1, 0) }, c{ addVertex(5.0f, 3.0f, 5.3f, 0, 1, 0) };
		output.insert(output.end(), { a, b, c });
		// 退化した三角形(頂点が重なる / 一直線)も入れる。
		const uint32_t d{ addVertex(1.0f, 0.0f, 1.0f, 0, 1, 0) }, e{ addVertex(2.0f, 0.0f, 1.0f, 0, 1, 0) }, f{ addVertex(3.0f, 0.0f, 1.0f, 0, 1, 0) };
		output.insert(output.end(), { d, d, e, d, e, f });
	}
	for (const float normalScale : { 0.0f, 0.5f })
	{
		for (const float quantile : { 1.0f, 0.99f, 0.5f })
		{
			const double expected{ std::max(RefQuantile(RefOneWay(mesh, lod0, output, normalScale, false), quantile),
				RefQuantile(RefOneWay(mesh, output, lod0, normalScale, true), quantile)) };
			const float actual{ MeshletLod0SampleError(mesh, lod0, output, 0, quantile, normalScale) };
			EXPECT_NEAR(actual, expected, 1.0e-4 * std::max(1.0, expected)) << "q " << quantile << " k " << normalScale;
		}
	}
	// §57 の大きい方の形(尺度はグループで 1 つ)。法線の項が効く k(位置の距離より大きくなる)と効かない k の両方で参照と合う。
	for (const float normalScale : { 0.05f, 2.0f })
	{
		for (const float quantile : { 1.0f, 0.5f })
		{
			const double length{ 0.8 };
			const double expected{ std::max(RefQuantile(RefOneWay(mesh, lod0, output, normalScale, false, length), quantile),
				RefQuantile(RefOneWay(mesh, output, lod0, normalScale, true, length), quantile)) };
			const float actual{ MeshletLod0SampleErrorMaxForm(mesh, lod0, output, 0, quantile, normalScale, static_cast<float>(length)) };
			EXPECT_NEAR(actual, expected, 1.0e-4 * std::max(1.0, expected)) << "大きい方の形 q " << quantile << " k " << normalScale;
		}
	}
	// 法線の項が効く k では、距離だけより大きい(項が入っている)。
	EXPECT_GT(MeshletLod0SampleErrorMaxForm(mesh, lod0, output, 0, 0.5f, 2.0f, 0.8f), MeshletLod0SampleError(mesh, lod0, output, 0, 0.5f, 0.0f));
	// 最大と P99 と中央値は違う値になる入力である(分位を無視する誤りを検出できる)。
	const float maxError{ MeshletLod0SampleError(mesh, lod0, output, 0, 1.0f, 0.0f) };
	const float p99{ MeshletLod0SampleError(mesh, lod0, output, 0, 0.99f, 0.0f) };
	const float median{ MeshletLod0SampleError(mesh, lod0, output, 0, 0.5f, 0.0f) };
	EXPECT_GT(maxError, p99);
	EXPECT_GT(p99, median);

	// 退化した三角形どうし: 一直線の上の標本は距離 0(重なる頂点で面の公式が 0 / 0 になっても線分で測る)。
	RenderMeshData line{};
	const auto add = [&](const float x)
	{
		StaticMeshVertex v{};
		v.position[0] = x;
		v.normal[1] = 1.0f;
		line.vertices.push_back(v);
		return static_cast<uint32_t>(line.vertices.size() - 1);
	};
	const uint32_t o{ add(0.0f) }, o2{ add(0.0f) }, one{ add(1.0f) }, half{ add(0.5f) };
	EXPECT_NEAR(MeshletLod0SampleError(line, { o, one, half }, { o, o2, one }, 0, 1.0f, 0.0f), 0.0f, 1.0e-6f);
}

// 被覆(シルエット)の差(MeshletCoverageDeviationOf。MeshletCookQuality.md §43): 細い棒が消えると「棒の半幅」程度の長さが出る、同じ面どうしは 0、
// 平板の内側の分割を変えただけ(輪郭は同じ)なら 0 に近い。参照と出力を入れ替えても同じ値(失った / 増えたの両方を見る)。
TEST(MeshletCookTest, CoverageDeviationFlagsVanishedThinRodAndIgnoresRetriangulation)
{
	RenderMeshData mesh{};
	const auto addVertex = [&](const float x, const float y, const float z)
	{
		StaticMeshVertex v{};
		v.position[0] = x;
		v.position[1] = y;
		v.position[2] = z;
		v.normal[1] = 1.0f;
		mesh.vertices.push_back(v);
		return static_cast<uint32_t>(mesh.vertices.size() - 1);
	};
	// 平板 2 m × 2 m(y = 0)。分割 A = 2 枚、分割 B = 中心を足した 4 枚(同じ輪郭)。
	const uint32_t p00{ addVertex(-1.0f, 0.0f, -1.0f) }, p10{ addVertex(1.0f, 0.0f, -1.0f) }, p01{ addVertex(-1.0f, 0.0f, 1.0f) }, p11{ addVertex(1.0f, 0.0f, 1.0f) };
	const uint32_t pc{ addVertex(0.0f, 0.0f, 0.0f) };
	const std::vector<uint32_t> plateA{ p00, p01, p10, p10, p01, p11 };
	const std::vector<uint32_t> plateB{ p00, p01, pc, p01, p11, pc, p11, p10, pc, p10, p00, pc };
	// 細い棒(幅 0.04 m・高さ 1 m の四角柱。平板の中央に立つ)。
	const float w{ 0.02f };
	std::vector<uint32_t> rod{};
	uint32_t ring[2][4]{};
	for (uint32_t level = 0; level < 2; ++level)
	{
		const float y{ level == 0 ? 0.0f : 1.0f };
		ring[level][0] = addVertex(-w, y, -w);
		ring[level][1] = addVertex(w, y, -w);
		ring[level][2] = addVertex(w, y, w);
		ring[level][3] = addVertex(-w, y, w);
	}
	for (uint32_t k = 0; k < 4; ++k)
	{
		const uint32_t a{ ring[0][k] }, b{ ring[0][(k + 1) % 4] }, c{ ring[1][(k + 1) % 4] }, d{ ring[1][k] };
		rod.insert(rod.end(), { a, b, c, a, c, d });
	}
	rod.insert(rod.end(), { ring[1][0], ring[1][1], ring[1][2], ring[1][0], ring[1][2], ring[1][3] });
	std::vector<uint32_t> plateWithRod{ plateA };
	plateWithRod.insert(plateWithRod.end(), rod.begin(), rod.end());

	const uint32_t resolution{ 200 }; // 格子の長辺 = 2 m + 余白 → 1 画素 ≈ 0.01 m(棒の幅 0.04 m = 4 画素)
	const MeshletCoverageDeviation same{ MeshletCoverageDeviationOf(mesh, plateA, plateA, resolution) };
	EXPECT_EQ(same.hausdorff, 0.0f);
	EXPECT_EQ(same.areaPerPerimeter, 0.0f);
	EXPECT_EQ(same.lostAreaFraction, 0.0f);

	// 分割だけが違う平板: 輪郭は同じ。斜めの方向では辺の上の画素中心の判定が 1 画素ずれうるので 1 画素以内。
	const MeshletCoverageDeviation retriangulated{ MeshletCoverageDeviationOf(mesh, plateA, plateB, resolution) };
	EXPECT_LE(retriangulated.hausdorff, 0.011f);
	EXPECT_LE(retriangulated.areaPerPerimeter, 0.005f);

	// 棒が消えた: 横から見ると幅 0.04 m・高さ 1 m の帯を失う → 最遠距離 ≈ 半幅 0.02 m(1 画素の離散化で ±0.01)。
	const MeshletCoverageDeviation vanished{ MeshletCoverageDeviationOf(mesh, plateWithRod, plateA, resolution) };
	EXPECT_GT(vanished.hausdorff, 0.01f);
	EXPECT_LT(vanished.hausdorff, 0.04f);
	EXPECT_GT(vanished.areaPerPerimeter, 0.005f);
	EXPECT_GT(vanished.lostAreaFraction, 0.0f);
	// 棒が消えた差は、分割の違いよりはっきり大きい(項として見分けられる)。
	EXPECT_GT(vanished.hausdorff, 2.0f * retriangulated.hausdorff + 0.005f);
	EXPECT_GT(vanished.areaPerPerimeter, 2.0f * retriangulated.areaPerPerimeter);
	// 参照と出力を入れ替えても同じ(増えた被覆も数える)。
	const MeshletCoverageDeviation appeared{ MeshletCoverageDeviationOf(mesh, plateA, plateWithRod, resolution) };
	EXPECT_NEAR(appeared.hausdorff, vanished.hausdorff, 1.0e-6f);
	EXPECT_NEAR(appeared.areaPerPerimeter, vanished.areaPerPerimeter, 1.0e-6f);
	EXPECT_EQ(appeared.lostAreaFraction, 0.0f);

	// どちらかが空なら 0。
	EXPECT_EQ(MeshletCoverageDeviationOf(mesh, {}, plateA, resolution).hausdorff, 0.0f);

	// opt-in を BuildMeshlets に通す: 既定(Off)と同じクラスタ(簡約の結果は変えない)で、誤差だけが下がらない。
	RenderMeshData grid{ MakeGridMesh(48, 48, 1.5f) };
	RenderMeshData withTerm{ grid };
	BuildMeshlets(grid, MeshletBuildOptions{});
	MeshletBuildDiagnostics diagnostics{};
	MeshletBuildOptions options{};
	options.coverageErrorTerm = MeshletCoverageErrorTerm::Hausdorff;
	options.coverageErrorAdd = true;
	options.coverageErrorScale = 1.0f;
	options.diagnostics = &diagnostics;
	BuildMeshlets(withTerm, options);
	ASSERT_EQ(withTerm.meshlets.size(), grid.meshlets.size());
	ASSERT_EQ(withTerm.meshletCullInfo.size(), grid.meshletCullInfo.size());
	uint64_t fromCoverage{ 0 };
	for (const MeshletBuildLevelDiagnostics& level : diagnostics.levels)
	{
		fromCoverage += level.stepErrorFromCoverage;
	}
	EXPECT_GT(fromCoverage, 0u) << "加算なら項 > 0 のグループは全部 Coverage に数える";
	for (size_t m = 0; m < grid.meshlets.size(); ++m)
	{
		EXPECT_EQ(withTerm.meshlets[m].triangleOffset, grid.meshlets[m].triangleOffset);
		EXPECT_EQ(withTerm.meshlets[m].counts, grid.meshlets[m].counts);
		EXPECT_GE(withTerm.meshletCullInfo[m].lodError, grid.meshletCullInfo[m].lodError);
	}
}

// §45: cook 時の多方向レンダリングによる重要度。平板の分割の違いは差 ≈ 0、細い棒が消えると差 > 0、箱に隠れた棒は露出 0。
// BuildMeshlets の opt-in(Measure)は既定と同じクラスタ・誤差で記録だけ足し、Scale は誤差だけ変える。
TEST(MeshletCookTest, ViewImportanceFlagsVanishedRodAndHiddenGroups)
{
	RenderMeshData mesh{};
	const auto addVertex = [&](const float x, const float y, const float z, const float nx, const float ny, const float nz)
	{
		StaticMeshVertex v{};
		v.position[0] = x;
		v.position[1] = y;
		v.position[2] = z;
		v.normal[0] = nx;
		v.normal[1] = ny;
		v.normal[2] = nz;
		mesh.vertices.push_back(v);
		return static_cast<uint32_t>(mesh.vertices.size() - 1);
	};
	// 平板 2 m × 2 m(y = 0)。分割 A = 2 枚、分割 B = 中心を足した 4 枚(同じ輪郭・同じ法線)。
	const uint32_t p00{ addVertex(-1.0f, 0.0f, -1.0f, 0.0f, 1.0f, 0.0f) }, p10{ addVertex(1.0f, 0.0f, -1.0f, 0.0f, 1.0f, 0.0f) };
	const uint32_t p01{ addVertex(-1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f) }, p11{ addVertex(1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f) };
	const uint32_t pc{ addVertex(0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f) };
	const std::vector<uint32_t> plateA{ p00, p01, p10, p10, p01, p11 };
	const std::vector<uint32_t> plateB{ p00, p01, pc, p01, p11, pc, p11, p10, pc, p10, p00, pc };
	// 細い棒(幅 0.04 m・高さ 1 m の四角柱。平板の中央に立つ。法線 = 側面の外向き)。
	const auto makeRod = [&](const float w, const float height, std::vector<uint32_t>& rod)
	{
		uint32_t ring[2][4]{};
		for (uint32_t level = 0; level < 2; ++level)
		{
			const float y{ level == 0 ? 0.0f : height };
			ring[level][0] = addVertex(-w, y, -w, -0.7f, 0.0f, -0.7f);
			ring[level][1] = addVertex(w, y, -w, 0.7f, 0.0f, -0.7f);
			ring[level][2] = addVertex(w, y, w, 0.7f, 0.0f, 0.7f);
			ring[level][3] = addVertex(-w, y, w, -0.7f, 0.0f, 0.7f);
		}
		for (uint32_t k = 0; k < 4; ++k)
		{
			const uint32_t a{ ring[0][k] }, b{ ring[0][(k + 1) % 4] }, c{ ring[1][(k + 1) % 4] }, d{ ring[1][k] };
			rod.insert(rod.end(), { a, b, c, a, c, d });
		}
		rod.insert(rod.end(), { ring[1][0], ring[1][1], ring[1][2], ring[1][0], ring[1][2], ring[1][3] });
	};
	std::vector<uint32_t> rod{};
	makeRod(0.02f, 1.0f, rod);
	std::vector<uint32_t> plateWithRod{ plateA };
	plateWithRod.insert(plateWithRod.end(), rod.begin(), rod.end());

	const uint32_t directions{ 32 };
	const uint32_t resolution{ 200 }; // 長辺 2 m + 余白 → 1 画素 ≈ 0.01 m(棒の幅 = 4 画素)
	const float eps{ 0.005f };
	// 分割だけが違う平板: 法線は同じ。被覆は辺の上の画素中心の判定で 1 画素ずれうる程度。
	const MeshletViewImportance retriangulated{ MeshletViewImportanceOf(mesh, plateA, plateA, plateB, directions, resolution, eps) };
	EXPECT_GT(retriangulated.directionsVisible, 0u);
	EXPECT_GT(retriangulated.visiblePixels, 0u);
	EXPECT_NEAR(retriangulated.Exposure(), 1.0f, 1.0e-3f) << "隠すものが無い平板の露出は 1";
	EXPECT_LE(retriangulated.LengthError(), 0.5f * retriangulated.pixelWorld);
	// 棒が消えた(隠すもの = 棒つきの平板 = LOD0): 横からは幅 0.04 m × 高さ 1 m の帯、上からは天面の 0.04 m 四方が差になる。
	const MeshletViewImportance vanished{ MeshletViewImportanceOf(mesh, plateWithRod, plateWithRod, plateA, directions, resolution, eps) };
	EXPECT_GT(vanished.diff8Pixels, 0u);
	EXPECT_GT(vanished.diff32Pixels, 0u);
	EXPECT_GT(vanished.LengthError(), 0.0f);
	EXPECT_GT(vanished.LengthError(), 4.0f * retriangulated.LengthError() + 0.2f * vanished.pixelWorld) << "棒が消える差は分割の違いよりはっきり大きい(輪郭は平板の分も含むので薄まる)";
	EXPECT_GT(vanished.silhouettePixels, 0u) << "棒の側面は背景に対する輪郭";
	// 向きが同じで縦横比だけ違う(同じ資産の中では画素の尺度が同じ)ことの確かめ: 同じ平板・同じ切り替えなら同じ値。
	const MeshletViewImportance again{ MeshletViewImportanceOf(mesh, plateWithRod, plateWithRod, plateA, directions, resolution, eps) };
	EXPECT_EQ(again.diff8Pixels, vanished.diff8Pixels);
	EXPECT_EQ(again.perimeterPixels, vanished.perimeterPixels);

	// 閉じた箱(1 m 立方)の中の棒: どの方向からも箱に隠れる → 露出 0・差 0・見えた方向 0。
	std::vector<uint32_t> box{};
	{
		const float h{ 0.5f };
		uint32_t c[8]{};
		for (uint32_t k = 0; k < 8; ++k)
		{
			const float sx{ (k & 1u) != 0 ? h : -h }, sy{ (k & 2u) != 0 ? h : -h }, sz{ (k & 4u) != 0 ? h : -h };
			c[k] = addVertex(sx, sy + 0.5f, sz, sx, sy, sz);
		}
		const uint32_t faces[6][4]{ { 0, 1, 3, 2 }, { 4, 6, 7, 5 }, { 0, 4, 5, 1 }, { 2, 3, 7, 6 }, { 0, 2, 6, 4 }, { 1, 5, 7, 3 } };
		for (const auto& f : faces)
		{
			box.insert(box.end(), { c[f[0]], c[f[1]], c[f[2]], c[f[0]], c[f[2]], c[f[3]] });
		}
	}
	std::vector<uint32_t> innerRod{};
	{
		// 棒は箱の中に浮かせる(床に触れると、床と同じ深度の画素が下から見えてしまう)。
		const size_t before{ mesh.vertices.size() };
		makeRod(0.02f, 0.4f, innerRod);
		for (size_t v = before; v < mesh.vertices.size(); ++v)
		{
			mesh.vertices[v].position[1] += 0.3f;
		}
	}
	std::vector<uint32_t> boxWithRod{ box };
	boxWithRod.insert(boxWithRod.end(), innerRod.begin(), innerRod.end());
	const MeshletViewImportance hidden{ MeshletViewImportanceOf(mesh, boxWithRod, innerRod, {}, directions, resolution, eps) };
	EXPECT_GT(hidden.coveredPixels, 0u);
	EXPECT_EQ(hidden.visiblePixels, 0u);
	EXPECT_EQ(hidden.directionsVisible, 0u);
	EXPECT_EQ(hidden.diff8Pixels, 0u);
	EXPECT_EQ(hidden.LengthError(), 0.0f);
	// 箱の外に立つ同じ棒は見える。
	std::vector<uint32_t> outerRod{};
	{
		const size_t before{ mesh.vertices.size() };
		makeRod(0.02f, 0.4f, outerRod);
		for (size_t v = before; v < mesh.vertices.size(); ++v)
		{
			mesh.vertices[v].position[0] += 2.0f;
		}
	}
	std::vector<uint32_t> boxWithOuterRod{ box };
	boxWithOuterRod.insert(boxWithOuterRod.end(), outerRod.begin(), outerRod.end());
	const MeshletViewImportance exposed{ MeshletViewImportanceOf(mesh, boxWithOuterRod, outerRod, {}, directions, resolution, eps) };
	EXPECT_GT(exposed.visiblePixels, 0u);
	EXPECT_GT(exposed.Exposure(), 0.5f);
	EXPECT_GT(exposed.diff32Pixels, 0u);

	// opt-in を BuildMeshlets に通す: Measure は既定と同じクラスタ・誤差で、グループごとの記録が dagGroups と同じ数だけ出る。
	RenderMeshData grid{ MakeGridMesh(48, 48, 1.5f) };
	RenderMeshData measured{ grid };
	RenderMeshData scaled{ grid };
	BuildMeshlets(grid, MeshletBuildOptions{});
	std::vector<MeshletViewImportance> records{};
	MeshletBuildOptions options{};
	options.viewImportance = MeshletViewImportanceMode::Measure;
	options.viewImportanceDirections = 8;
	options.viewImportanceResolution = 128;
	options.viewImportanceRecords = &records;
	BuildMeshlets(measured, options);
	ASSERT_EQ(measured.meshlets.size(), grid.meshlets.size());
	ASSERT_EQ(measured.dagGroups.size(), grid.dagGroups.size());
	EXPECT_EQ(records.size(), measured.dagGroups.size());
	EXPECT_GT(records.size(), 0u);
	for (size_t m = 0; m < grid.meshlets.size(); ++m)
	{
		EXPECT_EQ(measured.meshlets[m].counts, grid.meshlets[m].counts);
		EXPECT_EQ(measured.meshletCullInfo[m].lodError, grid.meshletCullInfo[m].lodError);
		EXPECT_EQ(measured.meshletCullInfo[m].parentError, grid.meshletCullInfo[m].parentError);
	}
	for (const MeshletViewImportance& r : records)
	{
		EXPECT_GT(r.directionsVisible, 0u) << "起伏のある格子はどのグループもどこかの方向から見える";
		EXPECT_LE(r.Exposure(), 1.0f);
	}
	// Scale は誤差を [min, max] × 段の誤差の中で変え、クラスタと単調性(親 ≥ 子)は変えない。
	options.viewImportance = MeshletViewImportanceMode::Scale;
	options.viewImportanceRecords = nullptr;
	BuildMeshlets(scaled, options);
	ASSERT_EQ(scaled.meshlets.size(), grid.meshlets.size());
	bool anyChanged{ false };
	for (size_t m = 0; m < grid.meshlets.size(); ++m)
	{
		EXPECT_EQ(scaled.meshlets[m].counts, grid.meshlets[m].counts);
		anyChanged = anyChanged || scaled.meshletCullInfo[m].lodError != grid.meshletCullInfo[m].lodError;
		if (scaled.meshletCullInfo[m].parentError < 1.0e30f)
		{
			EXPECT_GE(scaled.meshletCullInfo[m].parentError, scaled.meshletCullInfo[m].lodError);
		}
	}
	EXPECT_TRUE(anyChanged);
	// Rank は見えるグループの間で累積誤差の値の集合を配り直すだけ(多重集合は同じ・クラスタは同じ)。親 ≥ 子。
	// 同じ入力・同じ既定で build し直すと誤差が一致する(決定性。Rank の多重集合の比較の前提)。
	RenderMeshData fresh{ MakeGridMesh(48, 48, 1.5f) };
	BuildMeshlets(fresh, MeshletBuildOptions{});
	ASSERT_EQ(fresh.dagGroups.size(), grid.dagGroups.size());
	for (size_t g = 0; g < grid.dagGroups.size(); ++g)
	{
		EXPECT_EQ(fresh.dagGroups[g].error, grid.dagGroups[g].error) << "group " << g;
	}
	RenderMeshData ranked{ MakeGridMesh(48, 48, 1.5f) }; // build 済みの grid を写すと入力が変わる(足した頂点)ので元から作る
	options.viewImportance = MeshletViewImportanceMode::Rank;
	options.viewImportanceRecords = &records;
	BuildMeshlets(ranked, options);
	ASSERT_EQ(ranked.meshlets.size(), grid.meshlets.size());
	ASSERT_EQ(ranked.dagGroups.size(), grid.dagGroups.size());
	ASSERT_EQ(records.size(), ranked.dagGroups.size());
	std::vector<float> before{}, after{};
	for (size_t g = 0; g < grid.dagGroups.size(); ++g)
	{
		if (records[g].visiblePixels > 0)
		{
			before.push_back(grid.dagGroups[g].error);
			after.push_back(ranked.dagGroups[g].error);
		}
	}
	std::sort(before.begin(), before.end());
	std::sort(after.begin(), after.end());
	ASSERT_EQ(before.size(), after.size());
	for (size_t k = 0; k < before.size(); ++k)
	{
		EXPECT_LE(after[k], before[k] * (1.0f + 1.0e-4f)) << "配り直した値は元の多重集合(単調化で親が子 × (1 + 1e-6) に上がる分だけ)";
		EXPECT_GE(after[k], before[k] * (1.0f - 1.0e-6f));
	}
	for (size_t m = 0; m < grid.meshlets.size(); ++m)
	{
		EXPECT_EQ(ranked.meshlets[m].counts, grid.meshlets[m].counts);
		if (ranked.meshletCullInfo[m].parentError < 1.0e30f)
		{
			EXPECT_GT(ranked.meshletCullInfo[m].parentError, ranked.meshletCullInfo[m].lodError);
		}
	}
	for (size_t g = 0; g < ranked.dagGroups.size(); ++g)
	{
		for (const uint32_t member : ranked.dagGroups[g].members)
		{
			EXPECT_EQ(ranked.meshletCullInfo[member].parentError, ranked.dagGroups[g].error);
		}
		for (const uint32_t generated : ranked.dagGroups[g].generated)
		{
			EXPECT_EQ(ranked.meshletCullInfo[generated].lodError, ranked.dagGroups[g].error);
		}
	}
}

// §51.12: cook の変種の印(zen.exe --meshlet-variant と DagMatchCut が共有)。知らない印は false で、その印の前までしか当たらない。
// MeshletCookQuality.md §117.4: 頂点を動かす簡約(Hoppe)が足した頂点だけでできた三角形にも、元の材質が付く。
// 足した頂点は入力の三角形に現れないので、材質の多数決に「そのウェッジの元の入力頂点」(HoppeSimplifyResult::appendedOrigins)を渡さないと、
// グループで最多の材質になる(Venice の柱で、側面の材質の三角形が上下面の材質で描かれて別の模様を拾った)。
TEST(MeshletCookTest, HoppeKeepsMaterialSlotOfTrianglesMadeOfAppendedVertices)
{
	constexpr uint32_t kCells{ 48 };
	RenderMeshData mesh{ MakeGridMesh(kCells, kCells, 0.6f) }; // 起伏あり = 最適配置で頂点が動く
	const uint32_t originalVertexCount{ static_cast<uint32_t>(mesh.vertices.size()) };
	MeshletBuildOptions options{};
	for (const char* token : { "H", "HWD", "HA0", "HM", "HSU", "HLR", "HOL2", "HEM" })
	{
		ASSERT_TRUE(ApplyMeshletBuildVariantToken(options, token)) << token;
	}
	BuildMeshlets(mesh, options);
	ASSERT_FALSE(mesh.meshlets.empty());
	const uint32_t lod0Count{ mesh.meshletLods[0].meshletCount };
	const float splitZ{ static_cast<float>(kCells / 2) }; // MakeGridMesh: z < splitZ が slot 0、以降が slot 3
	uint32_t checked{ 0 };
	uint32_t appendedOnly{ 0 };
	uint32_t wrong{ 0 };
	for (uint32_t m = lod0Count; m < mesh.meshlets.size(); ++m)
	{
		const StaticMeshMeshlet& meshlet{ mesh.meshlets[m] };
		const std::vector<uint32_t> slots{ TriangleSlotsOf(mesh, meshlet) };
		const std::vector<std::array<uint32_t, 3>> triangles{ ExpandTriangles(mesh, meshlet) };
		ASSERT_EQ(slots.size(), triangles.size()) << "クラスタ " << m;
		for (size_t t = 0; t < triangles.size(); ++t)
		{
			float minZ{ FLT_MAX };
			float maxZ{ -FLT_MAX };
			bool allAppended{ true };
			for (const uint32_t v : triangles[t])
			{
				minZ = std::min(minZ, mesh.vertices[v].position[2]);
				maxZ = std::max(maxZ, mesh.vertices[v].position[2]);
				allAppended = allAppended && v >= originalVertexCount;
			}
			// 境の列をまたぐ三角形は判定しない(どちらの材質でもよい)。
			if (!(maxZ < splitZ - 0.5f) && !(minZ > splitZ + 0.5f))
			{
				continue;
			}
			++checked;
			appendedOnly += allAppended ? 1u : 0u;
			if (slots[t] != (maxZ < splitZ ? 0u : 3u))
			{
				++wrong;
				std::printf("[slot] cluster %u tri %zu slot %u z %.2f..%.2f appended %d\n", m, t, slots[t], minZ, maxZ, allAppended ? 1 : 0);
			}
		}
	}
	ASSERT_GT(checked, 0u);
	EXPECT_GT(appendedOnly, 0u) << "足した頂点だけの三角形が 1 枚も無い(検査の対象が出ていない)";
	EXPECT_EQ(wrong, 0u) << checked << " 枚中 " << wrong << " 枚の材質が場所と合わない";
}

TEST(MeshletCookTest, BuildVariantTokensApplyAndRejectUnknown)
{
	MeshletBuildOptions options{};
	EXPECT_TRUE(ApplyMeshletBuildVariant(options, ""));
	EXPECT_EQ(options.simplifier, MeshletBuildOptions{}.simplifier);
	EXPECT_TRUE(ApplyMeshletBuildVariant(options, "H+R1.03+F0+X3+L"));
	EXPECT_EQ(options.simplifier, MeshletSimplifier::Hoppe);
	EXPECT_EQ(options.attributeResolve, MeshletAttributeResolve::Refit);
	EXPECT_FLOAT_EQ(options.refit.budgetFactor, 1.03f);
	EXPECT_FALSE(options.attributeResolveFeedback);
	EXPECT_TRUE(options.refit.reuseExisting);
	EXPECT_FLOAT_EQ(options.refit.reuseDegrees, 3.0f);
	EXPECT_TRUE(options.refit.linearSolve);
	EXPECT_TRUE(ApplyMeshletBuildVariant(options, "V3+X+S"));
	EXPECT_EQ(options.simplifier, MeshletSimplifier::Meshopt);
	EXPECT_FLOAT_EQ(options.refit.reuseDegrees, 3.0f); // X だけは角度を変えない
	EXPECT_TRUE(options.refit.sharedSourceRaster);
	EXPECT_EQ(options.refit.resolution, 512u);
	MeshletBuildOptions untouched{};
	EXPECT_FALSE(ApplyMeshletBuildVariant(untouched, "V3+Q7+L")); // Q7 は知らない印 = 失敗。V3 までは当たり L は当たらない
	// §114.5〜§115.3 で足した印(全部 opt-in)。
	MeshletBuildOptions added{};
	EXPECT_TRUE(ApplyMeshletBuildVariant(added, "NP+UW1+GSW0+LK0.5+MV255+MT100+HOL2"));
	EXPECT_FALSE(added.simplifyPermissive);
	EXPECT_FLOAT_EQ(added.uv0AttributeWeight, 1.0f);
	EXPECT_EQ(added.groupSeamVertexWeight, 0u);
	EXPECT_FLOAT_EQ(added.lod0KeepRatio, 0.5f);
	EXPECT_EQ(added.maxClusterVertices, 255u);
	EXPECT_EQ(added.maxClusterTriangles, 100u);
	EXPECT_TRUE(added.hoppe.optimalAcrossLines);
	EXPECT_TRUE(added.hoppe.optimalAcrossLinesOnlyBetweenLines);
	MeshletBuildOptions hol{};
	EXPECT_TRUE(ApplyMeshletBuildVariant(hol, "HOL"));
	EXPECT_TRUE(hol.hoppe.optimalAcrossLines);
	EXPECT_FALSE(hol.hoppe.optimalAcrossLinesOnlyBetweenLines);
	EXPECT_FALSE(ApplyMeshletBuildVariant(untouched, "MV256")); // 255 を超える = 知らない印扱い
	EXPECT_FALSE(untouched.refit.linearSolve);
	EXPECT_FALSE(ApplyMeshletBuildVariantToken(untouched, "Rabc")); // 数でない
	EXPECT_FALSE(ApplyMeshletBuildVariantToken(untouched, "S8"));   // 格子が小さすぎる
	// MeshletCookQuality.md §116.12: GT<path> = グループごとの段の誤差の項の内訳を追記する(診断・opt-in)。
	MeshletBuildOptions groupTerms{};
	EXPECT_TRUE(groupTerms.groupTermDumpFile.empty());
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(groupTerms, "GTSaved/gt.txt"));
	EXPECT_EQ(groupTerms.groupTermDumpFile, "Saved/gt.txt");
	EXPECT_FALSE(ApplyMeshletBuildVariantToken(groupTerms, "GT")); // パスが無い = 知らない印
	// MeshletCookQuality.md §116.13: FL<n> = 段 n 未満のグループの誤差を 0 にする強制選択(診断・opt-in)。
	EXPECT_EQ(groupTerms.forceLevelBelow, 0u);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(groupTerms, "FL1"));
	EXPECT_EQ(groupTerms.forceLevelBelow, 1u);
	EXPECT_FALSE(ApplyMeshletBuildVariantToken(groupTerms, "FL0"));  // 0 = しない、は印では表せない
	EXPECT_FALSE(ApplyMeshletBuildVariantToken(groupTerms, "FLx"));  // 数でない
	// MeshletCookQuality.md §116.16: HSG = Hoppe の縮約の位置の候補のうち局所の体積を減らす側を捨てる(診断・opt-in)。
	EXPECT_FALSE(groupTerms.hoppe.shrinkGuard);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(groupTerms, "HSG"));
	EXPECT_TRUE(groupTerms.hoppe.shrinkGuard);
	// MeshletCookQuality.md §116.17: HVO = 外へ増やす配置、HLV<n> = 段 n 未満だけ Hoppe(混成)。
	EXPECT_FALSE(groupTerms.hoppe.outwardPlacement);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(groupTerms, "HVO"));
	EXPECT_TRUE(groupTerms.hoppe.outwardPlacement);
	EXPECT_EQ(groupTerms.hoppeMaxLevel, 0u);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(groupTerms, "HLV1"));
	EXPECT_EQ(groupTerms.hoppeMaxLevel, 1u);
	EXPECT_FALSE(ApplyMeshletBuildVariantToken(groupTerms, "HLV0"));
	// §117: HEM = Hoppe の段の誤差を meshoptimizer の尺度へ。
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(groupTerms, "HEM"));
	EXPECT_TRUE(groupTerms.hoppeErrorFromMeshopt);
	EXPECT_TRUE(groupTerms.hoppe.relaxTopologyWhenStalled);
	{
		MeshletBuildOptions weights{};
		EXPECT_TRUE(ApplyMeshletBuildVariantToken(weights, "HM"));
		EXPECT_TRUE(weights.hoppe.weightsFromSource);
		EXPECT_TRUE(ApplyMeshletBuildVariantToken(weights, "HWG")); // §117.6: 重みの尺度をグループの入力から
		EXPECT_FALSE(weights.hoppe.weightsFromSource);
	}
	EXPECT_FALSE(groupTerms.groupBudgetGlobal);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(groupTerms, "GQ")); // §117.9: 段の中の配分を共通の費用のしきい値で
	EXPECT_TRUE(groupTerms.groupBudgetGlobal);
	EXPECT_FALSE(groupTerms.hoppe.lerpUvs);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(groupTerms, "HUL")); // §117.3: UV0 の線形補間
	EXPECT_TRUE(groupTerms.hoppe.lerpUvs);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(groupTerms, "HNR"));
	EXPECT_FALSE(groupTerms.hoppe.relaxTopologyWhenStalled);
	EXPECT_FALSE(ApplyMeshletBuildVariantToken(groupTerms, "HLVx"));
	// MeshletCookQuality.md §116.19: HNV = 法線を解き直さない、HHE<deg> = 出力で硬いエッジを作るしきい値。
	EXPECT_TRUE(groupTerms.hoppe.solveNormals);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(groupTerms, "HNV"));
	EXPECT_FALSE(groupTerms.hoppe.solveNormals);
	EXPECT_FLOAT_EQ(groupTerms.hoppe.hardEdgeDegrees, 0.0f);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(groupTerms, "HHE45"));
	EXPECT_FLOAT_EQ(groupTerms.hoppe.hardEdgeDegrees, 45.0f);
	EXPECT_FALSE(ApplyMeshletBuildVariantToken(groupTerms, "HHE0"));
	EXPECT_FALSE(groupTerms.hoppe.shareNormals);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(groupTerms, "HSN"));
	EXPECT_TRUE(groupTerms.hoppe.shareNormals);

	// MeshletMultiMaterialClusters.md §5: SD = サブメッシュごとの DAG、M<w> = 材質の罰金の重み。
	MeshletBuildOptions material{};
	EXPECT_TRUE(ApplyMeshletBuildVariant(material, "SD+M1.5"));
	EXPECT_FALSE(material.wholeMeshDag);
	EXPECT_FLOAT_EQ(material.materialAttributeWeight, 1.5f);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(material, "M0"));
	EXPECT_FLOAT_EQ(material.materialAttributeWeight, 0.0f);
	EXPECT_FALSE(ApplyMeshletBuildVariantToken(material, "M-1")); // 負の重み
	EXPECT_FALSE(ApplyMeshletBuildVariantToken(material, "Mx"));  // 数でない
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(material, "W"));
	EXPECT_TRUE(material.lod0WholeMesh);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(material, "C0.1"));
	EXPECT_FLOAT_EQ(material.colorAttributeWeight, 0.1f);

	// MeshletCookQuality.md §94 / §95: EC = meshopt_SimplifyErrorClamped、GM = 段の誤差を max で積む、PS = 継ぎ目の頂点に Protect。
	MeshletBuildOptions seams{};
	EXPECT_FALSE(seams.simplifyErrorClamped);
	EXPECT_TRUE(seams.groupErrorMax) << "§99: max で積むのが既定";
	EXPECT_FALSE(seams.protectSeams);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(seams, "GS")); // §99: 和で積む(2026-11-07 までの既定)
	EXPECT_FALSE(seams.groupErrorMax);
	EXPECT_TRUE(ApplyMeshletBuildVariant(seams, "EC+GM+PS"));
	EXPECT_TRUE(seams.simplifyErrorClamped);
	EXPECT_TRUE(seams.groupErrorMax);
	EXPECT_TRUE(seams.protectSeams);
	EXPECT_FALSE(seams.softNormalsWithinCharts);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(seams, "SN")); // §96
	EXPECT_TRUE(seams.softNormalsWithinCharts);
	EXPECT_TRUE(seams.groupSpatialMerge);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(seams, "NC")); // §96
	EXPECT_FALSE(seams.groupSpatialMerge);
	EXPECT_FALSE(ApplyMeshletBuildVariantToken(seams, "GMx"));
	EXPECT_FLOAT_EQ(MeshletBuildOptions{}.groupErrorMinWeight, 1.0f);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(seams, "GA0.5"));
	EXPECT_FLOAT_EQ(seams.groupErrorMinWeight, 0.5f);
	EXPECT_FALSE(seams.groupErrorMax) << "GA<a> は GM(既定)を外して中間の式を通す";
	EXPECT_FALSE(ApplyMeshletBuildVariantToken(seams, "GA1.5")); // 0..1 の外
	// MeshletCookQuality.md §105: LD<k> = 段 L の誤差 × (1 + k)^(L + 1)(後処理・opt-in)。
	MeshletBuildOptions growth{};
	EXPECT_FLOAT_EQ(growth.levelErrorGrowth, 0.0f);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(growth, "LD0.5"));
	EXPECT_FLOAT_EQ(growth.levelErrorGrowth, 0.5f);
	EXPECT_TRUE(growth.groupErrorMax) << "LD は積み方(GM)を変えない";
	EXPECT_FALSE(ApplyMeshletBuildVariantToken(growth, "LD0"));
	EXPECT_FALSE(ApplyMeshletBuildVariantToken(growth, "LD5"));
	// MeshletCookQuality.md §106: FR<r> = 段 0 のグループだけ残す割合を r に(0.5 < r < 1)。
	MeshletBuildOptions firstLevel{};
	EXPECT_FLOAT_EQ(firstLevel.firstLevelTargetRatio, 0.0f);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(firstLevel, "FR0.75"));
	EXPECT_FLOAT_EQ(firstLevel.firstLevelTargetRatio, 0.75f);
	EXPECT_FALSE(ApplyMeshletBuildVariantToken(firstLevel, "FR0.5"));
	EXPECT_FALSE(ApplyMeshletBuildVariantToken(firstLevel, "FR1"));
	// MeshletCookQuality.md §109: Hoppe の値段側の摘み(計測用)。
	MeshletBuildOptions hoppeCost{};
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(hoppeCost, "HNS0.1"));
	EXPECT_FLOAT_EQ(hoppeCost.hoppe.normalScale, 0.1f);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(hoppeCost, "HSW0"));
	EXPECT_FLOAT_EQ(hoppeCost.hoppe.seamWeight, 0.0f);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(hoppeCost, "HND180"));
	EXPECT_FLOAT_EQ(hoppeCost.hoppe.maxNormalDeviationDegrees, 180.0f);
	EXPECT_FALSE(ApplyMeshletBuildVariantToken(hoppeCost, "HND0"));
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(hoppeCost, "HSA45")); // §110
	EXPECT_FLOAT_EQ(hoppeCost.hoppe.seamConstraintMinDegrees, 45.0f);
	EXPECT_FALSE(ApplyMeshletBuildVariantToken(hoppeCost, "HSA0"));
	EXPECT_FALSE(MeshletBuildOptions{}.hoppe.seamConstraintUvOnly);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(hoppeCost, "HSU")); // §110.5
	EXPECT_TRUE(hoppeCost.hoppe.seamConstraintUvOnly);
	EXPECT_TRUE(MeshletBuildOptions{}.hoppe.memorylessFaceCache);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(hoppeCost, "HNC")); // §112
	EXPECT_FALSE(hoppeCost.hoppe.memorylessFaceCache);
	EXPECT_FALSE(MeshletBuildOptions{}.hoppe.memorylessLazyRequeue);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(hoppeCost, "HLZ")); // §112.2
	EXPECT_TRUE(hoppeCost.hoppe.memorylessLazyRequeue);
	EXPECT_FALSE(MeshletBuildOptions{}.hoppe.memorylessRequeueRingEdges);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(hoppeCost, "HLR")); // §112.4
	EXPECT_TRUE(hoppeCost.hoppe.memorylessRequeueRingEdges);
	// MeshletCookQuality.md §111: GB<k> = 段の中の削減量の配分。
	MeshletBuildOptions budget{};
	EXPECT_FLOAT_EQ(budget.groupBudgetBalance, 0.0f);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(budget, "GB1"));
	EXPECT_FLOAT_EQ(budget.groupBudgetBalance, 1.0f);
	EXPECT_FALSE(ApplyMeshletBuildVariantToken(budget, "GB0"));
	EXPECT_FALSE(ApplyMeshletBuildVariantToken(budget, "GB9"));
	EXPECT_FLOAT_EQ(hoppeCost.normalAttributeWeight, 0.5f) << "HNS は meshopt の重みを変えない";

	// MeshletCookQuality.md §103: HE = Hoppe の配置を端点だけに。
	MeshletBuildOptions endpoints{};
	EXPECT_TRUE(endpoints.hoppe.optimalPlacement);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(endpoints, "HE"));
	EXPECT_FALSE(endpoints.hoppe.optimalPlacement);
	EXPECT_FALSE(endpoints.hoppe.normalizedPriority);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(endpoints, "HN")); // §103: 優先度を面積で正規化
	EXPECT_TRUE(endpoints.hoppe.normalizedPriority);
	EXPECT_EQ(endpoints.coverageErrorTerm, MeshletCoverageErrorTerm::Off);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(endpoints, "CV2")); // §103.5: 被覆の項(Hausdorff × 2・LOD0 基準・max)
	EXPECT_EQ(endpoints.coverageErrorTerm, MeshletCoverageErrorTerm::Hausdorff);
	EXPECT_TRUE(endpoints.coverageErrorFromLod0);
	EXPECT_FALSE(endpoints.coverageErrorAdd);
	EXPECT_FLOAT_EQ(endpoints.coverageErrorScale, 2.0f);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(endpoints, "CA"));
	EXPECT_EQ(endpoints.coverageErrorTerm, MeshletCoverageErrorTerm::AreaPerimeter);
	EXPECT_FALSE(ApplyMeshletBuildVariantToken(endpoints, "CV0"));
	EXPECT_EQ(endpoints.hoppe.quadricUpdate, HoppeQuadricUpdate::Rebuild);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(endpoints, "HC")); // §103.6: 二次形式を LOD0 から持ち越す
	EXPECT_EQ(endpoints.hoppe.quadricUpdate, HoppeQuadricUpdate::Carry);
	EXPECT_TRUE(endpoints.hoppe.weightsFromSource);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(endpoints, "HM"));
	EXPECT_EQ(endpoints.hoppe.quadricUpdate, HoppeQuadricUpdate::Memoryless);
	EXPECT_TRUE(endpoints.hoppe.preserveVolume);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(endpoints, "HV0")); // §103.7: 体積保存を外す
	EXPECT_FALSE(endpoints.hoppe.preserveVolume);

	// MeshletCookQuality.md §102: PF<k> = 位置の当てはめ(移動の上限 = k × 段の誤差)。
	MeshletBuildOptions positionFit{};
	EXPECT_FALSE(positionFit.positionFit);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(positionFit, "PF"));
	EXPECT_TRUE(positionFit.positionFit);
	EXPECT_FLOAT_EQ(positionFit.positionFitBudget, 1.0f);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(positionFit, "PF0.5"));
	EXPECT_FLOAT_EQ(positionFit.positionFitBudget, 0.5f);
	EXPECT_FALSE(ApplyMeshletBuildVariantToken(positionFit, "PF0"));

	// MeshletCookQuality.md §101: SG<k> = 段の誤差をこの段の両方向の標本誤差(法線の項 = k × グループの平均辺長 × 角度)に。
	MeshletBuildOptions stepSampled{};
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(stepSampled, "SG0.25"));
	EXPECT_EQ(stepSampled.lodErrorSource, MeshletLodErrorSource::StepSampled);
	EXPECT_FLOAT_EQ(stepSampled.lodErrorLod0NormalScale, 0.25f);
	EXPECT_FALSE(ApplyMeshletBuildVariantToken(stepSampled, "SG-1"));

	// MeshletCookQuality.md §100: GGM / GKM / GCM<x> = METIS で分ける(METIS の無いビルドでは印を受け付けない)。
	MeshletBuildOptions metis{};
	EXPECT_EQ(ApplyMeshletBuildVariantToken(metis, "GGM"), IsMetisAvailable());
	if (IsMetisAvailable())
	{
		EXPECT_TRUE(metis.graphCutGrouping);
		EXPECT_FALSE(metis.graphCutGroupingKway);
		EXPECT_EQ(metis.graphPartitionBackend, static_cast<uint8_t>(GraphPartitionBackend::Metis));
		EXPECT_TRUE(ApplyMeshletBuildVariantToken(metis, "GKM"));
		EXPECT_TRUE(metis.graphCutGroupingKway);
		EXPECT_TRUE(ApplyMeshletBuildVariantToken(metis, "GCM0.9"));
		EXPECT_EQ(metis.clusterPartitioning, MeshletClusterPartitioning::GraphCut);
		EXPECT_FLOAT_EQ(metis.graphCutFillTarget, 0.9f);
		EXPECT_FALSE(ApplyMeshletBuildVariantToken(metis, "GCM2")); // 充填の目標の外
	}

	// MeshletCookQuality.md §87 / §90: FA<k> = 充填を考える分割(接続の重み k。既定 1)、U<n> = 頂点を動かす簡約を段 n から、UN<w> = その段の法線の重み。
	MeshletBuildOptions partition{};
	EXPECT_TRUE(ApplyMeshletBuildVariant(partition, "FA+U1+UN0.5"));
	EXPECT_EQ(partition.clusterPartitioning, MeshletClusterPartitioning::FillAware);
	EXPECT_FLOAT_EQ(partition.fillAwareConnectivityWeight, 1.0f);
	EXPECT_EQ(partition.vertexUpdateFromLevel, 1u);
	EXPECT_FLOAT_EQ(partition.vertexUpdateNormalWeight, 0.5f);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(partition, "FA0"));
	EXPECT_FLOAT_EQ(partition.fillAwareConnectivityWeight, 0.0f);
	EXPECT_FALSE(ApplyMeshletBuildVariantToken(partition, "U0"));  // 段 0 は無い
	EXPECT_FALSE(ApplyMeshletBuildVariantToken(partition, "UNx")); // 数でない
	EXPECT_FALSE(ApplyMeshletBuildVariantToken(material, "C-1"));
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(material, "GC"));
	EXPECT_EQ(material.clusterPartitioning, MeshletClusterPartitioning::GraphCut);
	EXPECT_FLOAT_EQ(material.graphCutFillTarget, 1.0f);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(material, "GC0.9"));
	EXPECT_FLOAT_EQ(material.graphCutFillTarget, 0.9f);
	EXPECT_FALSE(ApplyMeshletBuildVariantToken(material, "GC2")); // 1 を超える充填
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(material, "GG"));
	EXPECT_TRUE(material.graphCutGrouping);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(material, "HWD"));
	EXPECT_TRUE(material.wholeMeshDagForHoppe);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(material, "EN0.5"));
	EXPECT_EQ(material.lodErrorSource, MeshletLodErrorSource::Lod0Sampled);
	EXPECT_FLOAT_EQ(material.lodErrorLod0NormalScale, 0.5f);
	EXPECT_EQ(material.lodErrorLod0NormalLength, MeshletLod0NormalLength::GroupMeanEdge);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(material, "ER0.1"));
	EXPECT_EQ(material.lodErrorLod0NormalLength, MeshletLod0NormalLength::GroupRadius);
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(material, "HA0"));
	EXPECT_FLOAT_EQ(material.hoppe.reportedAttributeScale, 0.0f);
	EXPECT_FALSE(ApplyMeshletBuildVariantToken(material, "HA-1"));
	EXPECT_TRUE(ApplyMeshletBuildVariantToken(material, "N0.75"));
	EXPECT_FLOAT_EQ(material.normalAttributeWeight, 0.75f);
	EXPECT_FALSE(ApplyMeshletBuildVariantToken(material, "N-1"));
}

// 構成(Debug / Profile)による cook の違いの切り分け(MeshletCookQuality.md §64)。合否なし。同じ入力を cook した配列の FNV-1a を出し、
// 両構成の exe の出力を見比べる。ケース = 既定の設定 / 固定あり / AttributeResolveKeepsDagWatertightAndLockedVertices の「1 点標本」と同じ設定。
// 入力の格子(MakeShadedGridMesh)は sin などで作るので構成で下位ビットが違う。Samples/Sandbox/Saved/MeshletCookHashInput.bin があれば頂点をそこから読み
// (無ければ書く)= 先に回した構成の入力を後の構成でも使って、cook だけの違いを見る。
TEST(MeshletCookTest, DISABLED_CookOutputHashForConfigComparison)
{
	const auto fnv = [](const void* data, const size_t bytes)
	{
		uint64_t h{ 14695981039346656037ull };
		const auto* b{ static_cast<const uint8_t*>(data) };
		for (size_t i = 0; i < bytes; ++i)
		{
			h = (h ^ b[i]) * 1099511628211ull;
		}
		return h;
	};
	const uint32_t cells{ 64 };
	RenderMeshData generated{ MakeShadedGridMesh(cells, 1.5f, false) };
	std::printf("[cookhash] 生成した入力の頂点 %016" PRIx64 "\n", static_cast<uint64_t>(fnv(generated.vertices.data(), generated.vertices.size() * sizeof(StaticMeshVertex))));
	const std::filesystem::path inputPath{ zen::test::FindSandboxCookedDir().parent_path().parent_path() / "Saved" / "MeshletCookHashInput.bin" };
	if (std::ifstream in{ inputPath, std::ios::binary }; in)
	{
		in.read(reinterpret_cast<char*>(generated.vertices.data()), static_cast<std::streamsize>(generated.vertices.size() * sizeof(StaticMeshVertex)));
		std::printf("[cookhash] 入力の頂点を読んだ: %s\n", inputPath.string().c_str());
	}
	else if (std::ofstream out{ inputPath, std::ios::binary }; out)
	{
		out.write(reinterpret_cast<const char*>(generated.vertices.data()), static_cast<std::streamsize>(generated.vertices.size() * sizeof(StaticMeshVertex)));
		std::printf("[cookhash] 入力の頂点を書いた: %s\n", inputPath.string().c_str());
	}
	// meshoptimizer だけ(Zen のコードを通さない)。同じ入力で簡約の出力が構成で同じか。
	{
		std::vector<uint32_t> out(generated.indices.size());
		float error{ 0.0f };
		const size_t count{ meshopt_simplify(out.data(), generated.indices.data(), generated.indices.size(), &generated.vertices[0].position[0],
			generated.vertices.size(), sizeof(StaticMeshVertex), generated.indices.size() / 2, FLT_MAX, meshopt_SimplifyErrorAbsolute, &error) };
		out.resize(count);
		std::vector<float> normals{};
		for (const StaticMeshVertex& v : generated.vertices)
		{
			normals.insert(normals.end(), { v.normal[0], v.normal[1], v.normal[2] });
		}
		const float weights[3]{ 0.5f, 0.5f, 0.5f };
		std::vector<uint32_t> outAttr(generated.indices.size());
		float errorAttr{ 0.0f };
		const size_t countAttr{ meshopt_simplifyWithAttributes(outAttr.data(), generated.indices.data(), generated.indices.size(),
			&generated.vertices[0].position[0], generated.vertices.size(), sizeof(StaticMeshVertex), normals.data(), sizeof(float) * 3, weights, 3,
			nullptr, generated.indices.size() / 2, FLT_MAX, meshopt_SimplifyErrorAbsolute, &errorAttr) };
		outAttr.resize(countAttr);
		std::printf("[cookhash] meshopt_simplify: %zu %016" PRIx64 " 誤差 %.9g / WithAttributes: %zu %016" PRIx64 " 誤差 %.9g\n", count,
			static_cast<uint64_t>(fnv(out.data(), out.size() * sizeof(uint32_t))), static_cast<double>(error), countAttr,
			static_cast<uint64_t>(fnv(outAttr.data(), outAttr.size() * sizeof(uint32_t))), static_cast<double>(errorAttr));
	}
	for (uint32_t which = 0; which < 3; ++which)
	{
		const RenderMeshData source{ generated };
		RenderMeshData mesh{ source };
		MeshletBuildDiagnostics diagnostics{};
		MeshletBuildOptions options{};
		std::vector<unsigned char> pinned{}; // options.pinnedVertexLock は span(持ち主はこの配列。BuildMeshlets より長く生きる)
		if (which >= 1)
		{
			pinned = OuterRingLock(source, cells);
			for (size_t v = 0; v < source.vertices.size(); ++v)
			{
				const float x{ source.vertices[v].position[0] };
				if (x == 21.0f || x == 43.0f)
				{
					pinned[v] = meshopt_SimplifyVertex_Lock;
				}
			}
			options = which == 1 ? MeshletBuildOptions{} : ResolveOptions(MeshletAttributeResolve::Point, 0);
			options.pinnedVertexLock = pinned;
			options.materialAttributeWeight = 0.5f;
		}
		options.diagnostics = &diagnostics;
		BuildMeshlets(mesh, options);
		uint64_t groups{ 14695981039346656037ull };
		for (const MeshletDagGroup& g : mesh.dagGroups)
		{
			groups ^= fnv(&g.level, sizeof(g.level)) ^ fnv(g.members.data(), g.members.size() * sizeof(uint32_t))
				^ fnv(g.generated.data(), g.generated.size() * sizeof(uint32_t)) ^ fnv(&g.error, sizeof(g.error));
			groups *= 1099511628211ull;
		}
		std::printf("[cookhash] case %u: vertices %zu %016" PRIx64 " / meshlets %zu %016" PRIx64 " / meshletVertices %016" PRIx64 " / meshletTriangles %016" PRIx64 " / cull %016" PRIx64 " / groups %zu %016" PRIx64 "\n",
			which, mesh.vertices.size(), static_cast<uint64_t>(fnv(mesh.vertices.data(), mesh.vertices.size() * sizeof(StaticMeshVertex))),
			mesh.meshlets.size(), static_cast<uint64_t>(fnv(mesh.meshlets.data(), mesh.meshlets.size() * sizeof(StaticMeshMeshlet))),
			static_cast<uint64_t>(fnv(mesh.meshletVertices.data(), mesh.meshletVertices.size() * sizeof(uint32_t))),
			static_cast<uint64_t>(fnv(mesh.meshletTriangles.data(), mesh.meshletTriangles.size() * sizeof(uint32_t))),
			static_cast<uint64_t>(fnv(mesh.meshletCullInfo.data(), mesh.meshletCullInfo.size() * sizeof(MeshletCullInfo))),
			mesh.dagGroups.size(), static_cast<uint64_t>(groups));
		for (size_t level = 0; level < diagnostics.levels.size(); ++level)
		{
			const MeshletBuildLevelDiagnostics& d{ diagnostics.levels[level] };
			std::printf("[cookhash]   段 %zu: クラスタ %" PRIu64 "・入力 %" PRIu64 "・グループ %" PRIu64 "・親 %" PRIu64 "・三角形 %" PRIu64 " → %" PRIu64 " → %" PRIu64 "\n", level,
				static_cast<uint64_t>(d.clusters), static_cast<uint64_t>(d.inputClusters), static_cast<uint64_t>(d.groups),
				static_cast<uint64_t>(d.groupsProgressed), static_cast<uint64_t>(d.inputTriangles),
				static_cast<uint64_t>(d.simplifiedTriangles), static_cast<uint64_t>(d.finalTriangles));
		}
	}
}

// 実アセットのひび割れの検査(MeshletCookQuality.md §64)。合否なし。依頼 = Samples/Sandbox/Saved/MeshletCrackAuditRequest.txt の `asset <GUID の 16 進> ...` 行
// (代理の物差しの標本と同じ形式)。元の資産を既定の設定で cook し、DAG の各グループで子の外周と親の外周が位置で一致しないグループを数える
// (CountDagGroupsWithBoundaryMismatch = ひび割れが起きない条件。開いた縁は比べない)。cook 本番の構成(Profile)と Debug の両方で回して比べる。
TEST(MeshletCookTest, DISABLED_RealAssetCrackAudit)
{
	const std::filesystem::path cookedDir{ zen::test::FindSandboxCookedDir() };
	ASSERT_FALSE(cookedDir.empty());
	std::ifstream request{ cookedDir.parent_path().parent_path() / "Saved" / "MeshletCrackAuditRequest.txt" };
	ASSERT_TRUE(request) << "依頼が無い";
	const std::map<std::string, std::filesystem::path> sources{ zen::test::hoppe_audit::SourceAssets(cookedDir) };
	std::string line{};
	uint32_t assets{ 0 }, assetsWithMismatch{ 0 };
	uint64_t groups{ 0 }, mismatched{ 0 }, totalMissing{ 0 }, totalMultiplicity{ 0 };
	while (std::getline(request, line))
	{
		std::istringstream fields{ line };
		std::string kind{}, hex{}, distance{}, name{};
		if (!(fields >> kind) || kind != "asset" || !(fields >> hex >> distance >> name))
		{
			continue;
		}
		const auto source{ sources.find(hex) };
		if (source == sources.end())
		{
			std::printf("[crack] %-28s 元の資産が無い\n", name.c_str());
			continue;
		}
		RenderMeshData mesh{};
		if (!zen::test::hoppe_audit::LoadCookInput(source->second, mesh))
		{
			std::printf("[crack] %-28s 読めない\n", name.c_str());
			continue;
		}
		BuildMeshlets(mesh, MeshletBuildOptions{});
		const uint32_t bad{ CountDagGroupsWithBoundaryMismatch(mesh) };
		uint64_t edgesByOpen[3]{};
		uint64_t edgesMissing{ 0 }, edgesMultiplicity{ 0 }; // 相手側に辺が全く無い / 辺はあるが使う回数だけ違う(非多様体・重なり)
		if (bad > 0)
		{
			std::vector<std::array<PositionKey, 3>> lod0{};
			for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
			{
				lod0.push_back({ PositionOf(mesh, mesh.indices[i]), PositionOf(mesh, mesh.indices[i + 1]), PositionOf(mesh, mesh.indices[i + 2]) });
			}
			std::set<PositionKey> openBorder{};
			for (const PositionEdge& edge : BoundaryEdgesOf(lod0))
			{
				openBorder.insert(edge.first);
				openBorder.insert(edge.second);
			}
			for (const MeshletDagGroup& group : mesh.dagGroups)
			{
				const std::set<PositionEdge> members{ BoundaryEdgesOf(PositionTrianglesOf(mesh, group.members)) };
				const std::set<PositionEdge> generated{ BoundaryEdgesOf(PositionTrianglesOf(mesh, group.generated)) };
				std::vector<PositionEdge> diff{};
				std::set_symmetric_difference(members.begin(), members.end(), generated.begin(), generated.end(), std::back_inserter(diff));
				const auto allEdges = [&](const std::vector<uint32_t>& clusters)
				{
					std::set<PositionEdge> edges{};
					for (const std::array<PositionKey, 3>& t : PositionTrianglesOf(mesh, clusters))
					{
						for (uint32_t e = 0; e < 3; ++e)
						{
							if (t[e] != t[(e + 1) % 3])
							{
								edges.insert(MakePositionEdge(t[e], t[(e + 1) % 3]));
							}
						}
					}
					return edges;
				};
				const std::set<PositionEdge> memberEdges{ allEdges(group.members) };
				const std::set<PositionEdge> generatedEdges{ allEdges(group.generated) };
				for (const PositionEdge& edge : diff)
				{
					const uint32_t open{ (openBorder.contains(edge.first) ? 1u : 0u) + (openBorder.contains(edge.second) ? 1u : 0u) };
					if (open == 2)
					{
						continue; // 両端が開いた縁の辺は比べない(CountDagGroupsWithBoundaryMismatch と同じ)
					}
					++edgesByOpen[open];
					const bool inBoth{ memberEdges.contains(edge) && generatedEdges.contains(edge) };
					edgesMissing += inBoth ? 0u : 1u;
					edgesMultiplicity += inBoth ? 1u : 0u;
				}
			}
		}
		++assets;
		assetsWithMismatch += bad > 0 ? 1u : 0u;
		groups += mesh.dagGroups.size();
		mismatched += bad;
		if (bad > 0)
		{
			std::printf("[crack] %-28s 外周が食い違うグループ %u / %zu(食い違った辺: 開いた縁の頂点 0 個 %" PRIu64 "・1 個 %" PRIu64 " / 相手側に辺が無い %" PRIu64 "・回数だけ違う %" PRIu64 ")\n",
				name.c_str(), bad, mesh.dagGroups.size(), static_cast<uint64_t>(edgesByOpen[0]), static_cast<uint64_t>(edgesByOpen[1]),
				static_cast<uint64_t>(edgesMissing), static_cast<uint64_t>(edgesMultiplicity));
			totalMissing += edgesMissing;
			totalMultiplicity += edgesMultiplicity;
		}
		std::fflush(stdout);
	}
	std::printf("[crack] 資産 %u(食い違いのある資産 %u)・グループ %" PRIu64 "・外周が食い違うグループ %" PRIu64 "・食い違った辺: 相手側に辺が無い %" PRIu64 "・回数だけ違う %" PRIu64 "\n",
		assets, assetsWithMismatch, static_cast<uint64_t>(groups), static_cast<uint64_t>(mismatched),
		static_cast<uint64_t>(totalMissing), static_cast<uint64_t>(totalMultiplicity));
}
