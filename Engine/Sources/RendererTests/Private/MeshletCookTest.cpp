#include <cstdint>
#include <cstdio>
#include <gtest/gtest.h>

#include <ZnMeshCook/RenderMesh.h>
#include <ZnMeshCook/MeshStreamingLayout.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Logging/Log.h>
#include "MeshletBoundsTestUtil.h"

#include <array>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <filesystem>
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
	BuildMeshlets(mesh);
	ASSERT_FALSE(mesh.meshlets.empty());

	// サブメッシュ(slot)ごとの「使ってよい頂点集合」。簡約は index の付け替えのみなので、
	// どの LOD の meshlet も自分の slot の頂点集合の内側に留まる(meshlet はスロットを跨がない)。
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
			EXPECT_TRUE(vertexSet.contains(mesh.meshletVertices[meshlet.vertexOffset + v]));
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
// (取り込みの溶接は全属性一致のときだけ)。index の共有だけで境界を判定すると、境界が固定されず両側で別々に動く。
TEST(MeshletCookTest, DagKeepsSplitMaterialBorderWatertight)
{
	// 分かれ方 2 通り: UV が違う(テクスチャの継ぎ目でもある)/ 法線だけが違う(硬いエッジ。継ぎ目としては守られない)。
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

// 簡約が進まないクラスタ(三角形ごとに UV まで分かれた = 守る継ぎ目だらけの領域)と隣り合う領域でも、DAG の各グループの
// 外周が簡約の前後で一致する。進まなかったクラスタをその段で根に確定させて以後の段から外すと、隣のグループが後の段で
// 簡約されるときに共有する縁が固定されず動く(ひび割れ)。Prune(非連結成分を消す)も、誤差上限が無いと同じグループに
// 入った離れた島を固定した縁ごと消して穴を開ける。
// sloppy への退避(MeshletCookQuality.md §3)は位置だけで併合するのでこの領域も縮めてしまい「止まる前提」が作れない。切って試す。
TEST(MeshletCookTest, DagKeepsBorderWithStalledRootsWatertight)
{
	RenderMeshData mesh{ MakeFacetedGrid(64, 24.0f, /*uniqueUvPerFace*/ true) };
	BuildMeshlets(mesh, MeshletBuildOptions{ .sloppyFallback = false });
	ASSERT_FALSE(mesh.dagGroups.empty());
	// 前提: 簡約が止まって根が残るクラスタがある。
	const MeshletDagMetrics metrics{ ComputeMeshletDagMetrics(mesh) };
	ASSERT_GT(metrics.rootClusterCount, 4u) << "前提が壊れた: 簡約が止まって根に残るクラスタが無い";
	EXPECT_EQ(CountDagGroupsWithBoundaryMismatch(mesh), 0u)
		<< "簡約の前後で DAG グループの外周が変わった(簡約が止まったクラスタとの境界が固定されていない・穴 = ひび割れ)";
}

// 小さい部品が多いメッシュ(柵・装飾の小物)も根まで縮む: 隣と縁を共有しない部品は、目標の三角形数に届くまで小さい順に
// 消す(遠くで小さい部品が消える = 正しい LOD。消した部品の半径を誤差に入れる)。消しても外周は変わらない(穴を開けない)。
TEST(MeshletCookTest, DagPrunesSmallDetachedPartsWithoutHoles)
{
	RenderMeshData mesh{ MakeGridMesh(32, 32, 1.5f) };
	mesh.subMeshes.assign(1, StaticMeshSubMesh{ .firstIndex = 0, .indexCount = static_cast<uint32_t>(mesh.indices.size()), .materialSlot = 0 });
	// グリッドの上 3m に、0.2m 角の閉じた箱(12 三角形)を 8×8 個、離して浮かべる。面ごとに UV を変える(テクスチャの
	// 継ぎ目 = 守られるので簡約では潰れない。部品として消すしか縮める手が無い)。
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

// 継ぎ目だらけで通常の簡約が止まる領域(上のテストと同じメッシュ)は、sloppy への退避(MeshletCookQuality.md §3)で根が減る。
// 退避はグループの外周が変わる結果(辺が消えた・穴で新しい縁が出来た・辺多様体でなくなった)を捨てるので、ひび割れも穴も出ない
// (上のテストと同じ検査)。退避の採用判定を外すと外周の検査が落ち、退避そのものを外すと根の数の比較が落ちる。
// 注: sloppy は位相を保たないので採用される結果は一部にとどまり、根まで縮む保証はない。
TEST(MeshletCookTest, SloppyFallbackReducesRootsOnSeamHeavyMeshWatertight)
{
	RenderMeshData withoutFallback{ MakeFacetedGrid(64, 24.0f, /*uniqueUvPerFace*/ true) };
	BuildMeshlets(withoutFallback, MeshletBuildOptions{ .sloppyFallback = false });
	RenderMeshData mesh{ MakeFacetedGrid(64, 24.0f, /*uniqueUvPerFace*/ true) };
	BuildMeshlets(mesh);
	ASSERT_FALSE(mesh.dagGroups.empty());
	const uint32_t rootsWithout{ ComputeMeshletDagMetrics(withoutFallback).rootClusterCount };
	const uint32_t rootsWith{ ComputeMeshletDagMetrics(mesh).rootClusterCount };
	EXPECT_LT(rootsWith, rootsWithout) << "sloppy への退避で根が減らない(退避が 1 つも採用されていない)";
	EXPECT_EQ(CountDagGroupsWithBoundaryMismatch(mesh), 0u) << "退避の結果でグループの外周が変わった(ひび割れ・穴)";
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
// 下限)。細い棒(長さ 1 m・太さ 0.1 m・10 分割・面ごとの UV = 簡約では潰れない)を小さなセル(0.05 m)の面の上に浮かべると、
// 辺の上限(最長辺 0.14 m)より部品の半径(約 0.5 m)が大きい。棒がまるごと消えたグループの段の誤差は半径以上になる。
// 式の max(…, 削除した部品の誤差) を外すと落ちる。
TEST(MeshletCookTest, PrunedComponentErrorIsNotCappedByEdgeLength)
{
	RenderMeshData mesh{ MakeGridMesh(32, 32, 0.0f) };
	constexpr float kCell{ 0.05f };
	for (StaticMeshVertex& v : mesh.vertices)
	{
		v.position[0] *= kCell;
		v.position[2] *= kCell;
	}
	mesh.subMeshes.assign(1, StaticMeshSubMesh{ .firstIndex = 0, .indexCount = static_cast<uint32_t>(mesh.indices.size()), .materialSlot = 0 });
	constexpr float kRodLength{ 1.0f };
	constexpr float kRodThickness{ 0.1f };
	constexpr uint32_t kRodSegments{ 10 };
	constexpr float kRodY{ 1.0f };
	constexpr uint32_t kRodsPerAxis{ 4 };
	for (uint32_t z = 0; z < kRodsPerAxis; ++z)
	{
		for (uint32_t x = 0; x < kRodsPerAxis; ++x)
		{
			const float ox{ 0.1f + 0.35f * static_cast<float>(x) };
			const float oz{ 0.1f + 0.35f * static_cast<float>(z) };
			// 4 つの側面を長さ方向に kRodSegments 分割(面ごとに UV をずらす = 継ぎ目として守られ、通常の簡約では潰れない)。
			for (uint32_t side = 0; side < 4; ++side)
			{
				for (uint32_t seg = 0; seg < kRodSegments; ++seg)
				{
					const uint32_t base{ static_cast<uint32_t>(mesh.vertices.size()) };
					for (uint32_t k = 0; k < 4; ++k)
					{
						const float along{ ox + kRodLength * static_cast<float>(seg + (k & 1u)) / static_cast<float>(kRodSegments) };
						const float across{ ((k >> 1) != 0 ? kRodThickness : 0.0f) };
						StaticMeshVertex v{};
						v.position[0] = along;
						v.position[1] = kRodY + ((side & 1u) != 0 ? across : ((side & 2u) != 0 ? kRodThickness : 0.0f));
						v.position[2] = oz + ((side & 1u) != 0 ? ((side & 2u) != 0 ? kRodThickness : 0.0f) : across);
						v.normal[1] = 1.0f;
						v.uv[0] = static_cast<float>(side * kRodSegments + seg) + static_cast<float>(k & 1u);
						v.uv[1] = static_cast<float>(k >> 1);
						mesh.vertices.push_back(v);
					}
					mesh.indices.insert(mesh.indices.end(), { base, base + 1, base + 2, base + 2, base + 1, base + 3 });
				}
			}
		}
	}
	mesh.subMeshes[0].indexCount = static_cast<uint32_t>(mesh.indices.size());
	mesh.boundsMax = Vector3f{ 32.0f * kCell, kRodY + kRodThickness, 32.0f * kCell };
	BuildMeshlets(mesh);
	ASSERT_FALSE(mesh.dagGroups.empty());
	const auto rodTriangles{ [&](const std::vector<uint32_t>& meshletIndices)
	{
		uint32_t count{ 0 };
		for (const uint32_t m : meshletIndices)
		{
			for (const std::array<uint32_t, 3>& t : ExpandTriangles(mesh, mesh.meshlets[m]))
			{
				count += mesh.vertices[t[0]].position[1] >= kRodY ? 1u : 0u;
			}
		}
		return count;
	} };
	uint32_t prunedGroups{ 0 };
	for (const MeshletDagGroup& group : mesh.dagGroups)
	{
		const uint32_t before{ rodTriangles(group.members) };
		const uint32_t after{ rodTriangles(group.generated) };
		// 棒は 80 三角形(4 面 × 10 分割 × 2)。簡約で潰れないので、減るのは部品ごと消えたとき(80 の倍数)。
		if (before == after || before - after < 80)
		{
			continue;
		}
		float maxChildError{ 0.0f };
		for (const uint32_t member : group.members)
		{
			maxChildError = (std::max)(maxChildError, mesh.meshletCullInfo[member].lodError);
		}
		++prunedGroups;
		EXPECT_GE(group.error - maxChildError, 0.45f) << "棒(半径 約 0.5 m)が消えたグループの段の誤差が辺の上限(0.14 m)で打ち消されている";
	}
	EXPECT_GT(prunedGroups, 0u) << "前提: 棒がまるごと消えたグループが無い(部品の削除が起きていない)";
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
	BuildMeshlets(mesh);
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
		uint32_t i{ 0 };
		while (i < nodeCount)
		{
			const MeshletHierarchyNode& node{ nodes[i] };
			const float dx{ node.center[0] - camera[0] };
			const float dy{ node.center[1] - camera[1] };
			const float dz{ node.center[2] - camera[2] };
			const float centerDistance{ std::sqrt(dx * dx + dy * dy + dz * dz) };
			const float distance{ std::max(centerDistance - node.radius, 1.0e-3f) };
			const float farthest{ std::max(centerDistance + node.radius, 1.0e-3f) };
			if (node.maxParentError / distance <= threshold || node.minSelfError / farthest > threshold)
			{
				i = node.skip; // 下のどのグループの親も十分細かい / 下のどのクラスタも粗すぎる = 切り口に入るクラスタが無い
				continue;
			}
			for (uint32_t k = 0; k < node.memberCount; ++k)
			{
				candidates.insert(members[node.memberOffset + k]);
			}
			++i;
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
	EXPECT_GE(mesh.meshletHierarchy[0], 3u) << "前提: DAG が 3 段以上(段ごとの木 + 根のクラスタ)";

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
		nodeAt(broken, internal)->skip = internal; // 部分木の次を指さない
		EXPECT_FALSE(valid(broken)) << "skip が不正";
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
				nodes[t].skip = t + 1;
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
		std::vector<uint32_t> broken{ mesh.meshletHierarchy };
		nodeAt(broken, internal + 1)->skip = internal + 1; // 子の skip が自分を指す(検証が止まらずに false を返す)
		EXPECT_FALSE(valid(broken)) << "子の skip の自己参照";
	}
	{
		// 葉とクラスタの対応(カリング情報と突き合わせる): 根のクラスタの葉の誤差を 0 にすると、捨てられうる葉になる。
		const Span<const MeshletCullInfo> cullInfo{ mesh.meshletCullInfo.data(), mesh.meshletCullInfo.size() };
		ASSERT_TRUE(ValidateMeshletHierarchy(Span<const uint32_t>{ mesh.meshletHierarchy.data(), mesh.meshletHierarchy.size() },
			clusterCount, nullptr, cullInfo));
		std::vector<uint32_t> broken{ mesh.meshletHierarchy };
		const uint32_t lastTree{ broken[kHeaderWords + broken[0] - 1] };
		ASSERT_EQ(nodeAt(broken, lastTree)->maxParentError, FLT_MAX) << "前提: 最後の木 = 根のクラスタの葉";
		nodeAt(broken, lastTree)->maxParentError = 0.0f;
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
