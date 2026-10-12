#include <cstdint>
#include <cstdio>
#include <gtest/gtest.h>

#include <ZnMeshCook/ClusterPartition.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnMeshCook/MeshStreamingLayout.h>
#include <ZnCore/Misc/ThirdPartyWarnings.h>

ZEN_THIRD_PARTY_INCLUDES_START
#include <meshoptimizer.h>
ZEN_THIRD_PARTY_INCLUDES_END
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Logging/Log.h>
#include "MeshletBoundsTestUtil.h"

#include <array>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <filesystem>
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

TEST(MeshletCookTest, KeepsMaterialSlotPartition)
{
	RenderMeshData mesh{ MakeGridMesh(32, 32) };
	const uint32_t originalVertexCount{ static_cast<uint32_t>(mesh.vertices.size()) };
	BuildMeshlets(mesh);
	ASSERT_FALSE(mesh.meshlets.empty());

	// サブメッシュ(slot)ごとの「使ってよい頂点集合」。元の頂点は自分の slot の頂点集合の内側に留まる(meshlet はスロットを跨がない)。
	// 簡約が末尾へ足した頂点(動かした頂点)は元の集合に無いので除く。
	std::array<std::set<uint32_t>, 2> allowed{};
	for (size_t s = 0; s < mesh.subMeshes.size(); ++s)
	{
		const StaticMeshSubMesh& subMesh{ mesh.subMeshes[s] };
		for (uint32_t i = 0; i < subMesh.indexCount; ++i)
		{
			allowed[s].insert(mesh.indices[subMesh.firstIndex + i]);
		}
	}
	for (const StaticMeshMeshlet& meshlet : mesh.meshlets)
	{
		const uint32_t slot{ SlotOf(meshlet) };
		ASSERT_TRUE(slot == 0 || slot == 3);
		const std::set<uint32_t>& vertexSet{ allowed[slot == 0 ? 0 : 1] };
		for (uint32_t v = 0; v < VertexCountOf(meshlet); ++v)
		{
			const uint32_t vertex{ mesh.meshletVertices[meshlet.vertexOffset + v] };
			EXPECT_TRUE(vertex >= originalVertexCount || vertexSet.contains(vertex));
		}
	}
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
	// 収束: 完全収束 = サブメッシュ数(2)の root。細切れ許容でも 8 まで。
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
	// 上限は絶対単位の属性誤差の過大評価に掛けるもの。尺度不変の重み(既定)では属性誤差が辺より小さくなり上限が効かないので、絶対単位で見る。
	BuildMeshlets(mesh, MeshletBuildOptions{ .quadricSimplify = false, .scaleInvariantWeights = false });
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
	BuildMeshlets(mesh, MeshletBuildOptions{ .sloppyFallback = false, .scaleInvariantWeights = true, .colorAttributeWeight = 0.5f,
		.discontinuityBound = MeshletDiscontinuityBound::Full });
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
			BuildMeshlets(mesh, MeshletBuildOptions{ .sloppyFallback = false, .diagnostics = &diagnostics, .scaleInvariantWeights = true,
				.colorAttributeWeight = 0.5f, .discontinuityBound = bound, .pinnedVertexLock = pinned });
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
		{ "grid", MakeGridMesh(64, 64, 1.5f), true, false },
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
			EXPECT_EQ(a.groupsProgressed, e.groupsProgressed);
			EXPECT_EQ(a.clustersParented, e.clustersParented);
			EXPECT_EQ(a.groups, a.groupsProgressed + a.groupsCarriedTooSmall + a.groupsCarriedNoProgress + a.groupsCarriedEmptyEmit);
			EXPECT_EQ(a.inputClusters, a.clustersParented + a.clustersCarried + a.clustersUngroupable);
			EXPECT_EQ(a.groupsProgressed,
				a.stepErrorFromSimplify + a.stepErrorFromSloppy + a.stepErrorEdgeCapped + a.stepErrorFromPrune + a.stepErrorFromDiscontinuity + a.stepErrorOther);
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
		// 固定の内訳: 2 サブメッシュの格子は段 1 でサブメッシュ境界が固定され、継ぎ目だらけの格子は継ぎ目の位置が数えられる(固定ではない)。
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
	from.levels.assign(3, filled);
	MeshletBuildDiagnostics into{};
	AccumulateMeshletBuildDiagnostics(into, from);
	EXPECT_EQ(into.previousBorderVertices, 7u);
	EXPECT_EQ(into.releasedBorderVertices, 3u);
	EXPECT_EQ(into.dagLevels, 2u);
	ASSERT_EQ(into.levels.size(), 3u) << "段の表が足した段まで伸びていない";
	for (size_t L = 0; L < into.levels.size(); ++L)
	{
		EXPECT_EQ(0, std::memcmp(&into.levels[L], &filled, sizeof(Level))) << "段 " << L << " に足されていない欄がある";
	}
	// 2 回目: 和の欄は 2 倍、最大の欄は同じ、dagLevels は最大。
	AccumulateMeshletBuildDiagnostics(into, from);
	EXPECT_EQ(into.previousBorderVertices, 14u);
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
