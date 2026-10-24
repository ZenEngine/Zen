// 植生(Foliage.md M0/M5): 「幹(連結面)+ 葉(非連結の小 quad 群)」の合成木を meshlet LOD DAG に通し、
// ランタイムと同じ cut(lodError <= T && parentError > T)を閾値 T ごとに取って、葉の総面積が
// LOD0 比でどれだけ残るかを計測する。通常簡約(Prune 有)は葉を丸ごと消す = 遠景で木が骨になる。
#include <cstdint>
#include <cstdio>
#include <gtest/gtest.h>

#include <ZnMeshCook/RenderMesh.h>
#include "MeshletBoundsTestUtil.h"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <vector>

using namespace zen;

namespace
{
	constexpr uint32_t kTrunkSlot{ 0 };
	constexpr uint32_t kLeafSlot{ 1 };

	struct Lcg final
	{
		uint32_t state;
		[[nodiscard]] float Next01() noexcept
		{
			state = state * 1664525u + 1013904223u;
			return static_cast<float>(state >> 8) * (1.0f / 16777216.0f);
		}
	};

	void PushVertex(RenderMeshData& mesh, float x, float y, float z, float nx, float ny, float nz, float u, float v)
	{
		StaticMeshVertex vert{};
		vert.position[0] = x; vert.position[1] = y; vert.position[2] = z;
		vert.normal[0] = nx; vert.normal[1] = ny; vert.normal[2] = nz;
		vert.uv[0] = u; vert.uv[1] = v;
		vert.tangent[3] = 1.0f;
		mesh.vertices.push_back(vert);
	}

	// 合成木: 幹 = 円柱(rings × segments、上に向かって細る)/ 葉 = 樹冠球内にランダム配置した小 quad。
	// 葉は互いに頂点を共有しない(= 非連結成分の集合。本物の実ポリゴン葉と同じ位相)。
	RenderMeshData MakeSyntheticTree(const uint32_t leafCount, const float leafSize, const uint32_t seed)
	{
		RenderMeshData mesh{};
		Lcg rng{ seed };

		// --- 幹(slot 0)---
		constexpr uint32_t kRings{ 48 };
		constexpr uint32_t kSegments{ 24 };
		constexpr float kHeight{ 6.0f };
		for (uint32_t r = 0; r <= kRings; ++r)
		{
			const float t{ static_cast<float>(r) / static_cast<float>(kRings) };
			const float radius{ 0.35f * (1.0f - 0.7f * t) };
			for (uint32_t s = 0; s < kSegments; ++s)
			{
				const float a{ 6.2831853f * static_cast<float>(s) / static_cast<float>(kSegments) };
				const float nx{ std::cos(a) }, nz{ std::sin(a) };
				PushVertex(mesh, nx * radius, t * kHeight, nz * radius, nx, 0.0f, nz,
					static_cast<float>(s) / static_cast<float>(kSegments), t);
			}
		}
		std::vector<uint32_t> trunk{};
		for (uint32_t r = 0; r < kRings; ++r)
		{
			for (uint32_t s = 0; s < kSegments; ++s)
			{
				const uint32_t s1{ (s + 1) % kSegments };
				const uint32_t i00{ r * kSegments + s }, i01{ r * kSegments + s1 };
				const uint32_t i10{ (r + 1) * kSegments + s }, i11{ (r + 1) * kSegments + s1 };
				trunk.insert(trunk.end(), { i00, i10, i01, i01, i10, i11 });
			}
		}

		// --- 葉(slot 1)---
		std::vector<uint32_t> leaves{};
		const float canopyCenterY{ kHeight * 0.8f };
		const float canopyRadius{ 2.5f };
		for (uint32_t i = 0; i < leafCount; ++i)
		{
			// 樹冠球内の一様サンプル(棄却)。
			float px, py, pz;
			do
			{
				px = rng.Next01() * 2.0f - 1.0f;
				py = rng.Next01() * 2.0f - 1.0f;
				pz = rng.Next01() * 2.0f - 1.0f;
			} while (px * px + py * py + pz * pz > 1.0f);
			px *= canopyRadius; py *= canopyRadius; pz *= canopyRadius;
			py += canopyCenterY;

			// ランダム法線 → 面内の基底 2 本。
			float nx{ rng.Next01() * 2.0f - 1.0f }, ny{ rng.Next01() * 2.0f - 1.0f }, nz{ rng.Next01() * 2.0f - 1.0f };
			const float nl{ std::sqrt(nx * nx + ny * ny + nz * nz) + 1e-6f };
			nx /= nl; ny /= nl; nz /= nl;
			float ax{ 0.0f }, ay{ 1.0f }, az{ 0.0f };
			if (std::fabs(ny) > 0.9f) { ax = 1.0f; ay = 0.0f; }
			float ux{ ay * nz - az * ny }, uy{ az * nx - ax * nz }, uz{ ax * ny - ay * nx };
			const float ul{ std::sqrt(ux * ux + uy * uy + uz * uz) + 1e-6f };
			ux /= ul; uy /= ul; uz /= ul;
			const float vx{ ny * uz - nz * uy }, vy{ nz * ux - nx * uz }, vz{ nx * uy - ny * ux };

			const float h{ leafSize * 0.5f };
			const uint32_t base{ static_cast<uint32_t>(mesh.vertices.size()) };
			PushVertex(mesh, px - ux * h - vx * h, py - uy * h - vy * h, pz - uz * h - vz * h, nx, ny, nz, 0.0f, 0.0f);
			PushVertex(mesh, px + ux * h - vx * h, py + uy * h - vy * h, pz + uz * h - vz * h, nx, ny, nz, 1.0f, 0.0f);
			PushVertex(mesh, px + ux * h + vx * h, py + uy * h + vy * h, pz + uz * h + vz * h, nx, ny, nz, 1.0f, 1.0f);
			PushVertex(mesh, px - ux * h + vx * h, py - uy * h + vy * h, pz - uz * h + vz * h, nx, ny, nz, 0.0f, 1.0f);
			leaves.insert(leaves.end(), { base, base + 1, base + 2, base, base + 2, base + 3 });
		}

		mesh.subMeshes.push_back(StaticMeshSubMesh{
			.firstIndex = 0, .indexCount = static_cast<uint32_t>(trunk.size()), .materialSlot = kTrunkSlot });
		mesh.subMeshes.push_back(StaticMeshSubMesh{
			.firstIndex = static_cast<uint32_t>(trunk.size()),
			.indexCount = static_cast<uint32_t>(leaves.size()), .materialSlot = kLeafSlot });
		mesh.indices = std::move(trunk);
		mesh.indices.insert(mesh.indices.end(), leaves.begin(), leaves.end());
		mesh.boundsMin = Vector3f{ -canopyRadius, 0.0f, -canopyRadius };
		mesh.boundsMax = Vector3f{ canopyRadius, canopyCenterY + canopyRadius, canopyRadius };
		return mesh;
	}

	[[nodiscard]] uint32_t TriCountOf(const StaticMeshMeshlet& meshlet) { return (meshlet.counts >> 8) & 0xFF; }
	[[nodiscard]] uint32_t SlotOf(const StaticMeshMeshlet& meshlet) { return meshlet.counts >> 16; }

	[[nodiscard]] double TriangleArea(const RenderMeshData& mesh, uint32_t i0, uint32_t i1, uint32_t i2)
	{
		const float* a{ mesh.vertices[i0].position };
		const float* b{ mesh.vertices[i1].position };
		const float* c{ mesh.vertices[i2].position };
		const double e1[3]{ b[0] - a[0], b[1] - a[1], b[2] - a[2] };
		const double e2[3]{ c[0] - a[0], c[1] - a[1], c[2] - a[2] };
		const double cx{ e1[1] * e2[2] - e1[2] * e2[1] };
		const double cy{ e1[2] * e2[0] - e1[0] * e2[2] };
		const double cz{ e1[0] * e2[1] - e1[1] * e2[0] };
		return 0.5 * std::sqrt(cx * cx + cy * cy + cz * cz);
	}

	[[nodiscard]] double MeshletArea(const RenderMeshData& mesh, const StaticMeshMeshlet& meshlet)
	{
		double area{ 0.0 };
		for (uint32_t t = 0; t < TriCountOf(meshlet); ++t)
		{
			const uint32_t packed{ mesh.meshletTriangles[meshlet.triangleOffset + t] };
			const uint32_t i0{ mesh.meshletVertices[meshlet.vertexOffset + (packed & 0xFF)] };
			const uint32_t i1{ mesh.meshletVertices[meshlet.vertexOffset + ((packed >> 8) & 0xFF)] };
			const uint32_t i2{ mesh.meshletVertices[meshlet.vertexOffset + ((packed >> 16) & 0xFF)] };
			area += TriangleArea(mesh, i0, i1, i2);
		}
		return area;
	}

	struct CutStats final
	{
		double leafArea{ 0.0 };
		double trunkArea{ 0.0 };
		uint32_t leafTriangles{ 0 };
		uint32_t trunkTriangles{ 0 };
		uint32_t clusters{ 0 };
	};

	// ランタイムの cut と同じ選択: lodError <= T && parentError > T(MeshletCull.slang の判定を
	// メッシュローカル誤差のまま適用 = 「全クラスタが同じ距離にある」理想化)。
	[[nodiscard]] CutStats EvaluateCut(const RenderMeshData& mesh, const float threshold)
	{
		CutStats stats{};
		for (size_t m = 0; m < mesh.meshlets.size(); ++m)
		{
			const MeshletCullInfo& info{ mesh.meshletCullInfo[m] };
			if (!(info.lodError <= threshold && info.parentError > threshold))
			{
				continue;
			}
			const StaticMeshMeshlet& meshlet{ mesh.meshlets[m] };
			const double area{ MeshletArea(mesh, meshlet) };
			if (SlotOf(meshlet) == kLeafSlot)
			{
				stats.leafArea += area;
				stats.leafTriangles += TriCountOf(meshlet);
			}
			else
			{
				stats.trunkArea += area;
				stats.trunkTriangles += TriCountOf(meshlet);
			}
			++stats.clusters;
		}
		return stats;
	}

	// 幹の三角形数が LOD0 比 targetRatio 以下になる最小の閾値(= 「幹が N 分の 1 に粗くなった距離」)。
	[[nodiscard]] float ThresholdWhereTrunkReaches(const RenderMeshData& mesh, const CutStats& lod0, const double targetRatio)
	{
		std::vector<float> candidates{};
		for (const MeshletCullInfo& info : mesh.meshletCullInfo)
		{
			if (info.lodError > 0.0f && info.lodError < FLT_MAX) { candidates.push_back(info.lodError); }
		}
		std::sort(candidates.begin(), candidates.end());
		for (const float t : candidates)
		{
			const CutStats s{ EvaluateCut(mesh, t) };
			if (static_cast<double>(s.trunkTriangles) <= static_cast<double>(lod0.trunkTriangles) * targetRatio)
			{
				return t;
			}
		}
		return candidates.empty() ? 0.0f : candidates.back();
	}

	struct Retention final
	{
		double atTrunkQuarter{ 1.0 };   // 幹が 1/4 になった cut での葉面積比
		double atTrunkSixteenth{ 1.0 }; // 幹が 1/16 になった cut での葉面積比
		double atCoarsest{ 1.0 };       // 最粗 cut(閾値 ∞ 直前)での葉面積比
	};

	[[nodiscard]] Retention MeasureLeafRetention(const RenderMeshData& mesh, const char* label)
	{
		const CutStats lod0{ EvaluateCut(mesh, 0.0f) };
		EXPECT_GT(lod0.leafArea, 0.0);
		const float tQuarter{ ThresholdWhereTrunkReaches(mesh, lod0, 0.25) };
		const float tSixteenth{ ThresholdWhereTrunkReaches(mesh, lod0, 1.0 / 16.0) };
		float tMax{ 0.0f };
		for (const MeshletCullInfo& info : mesh.meshletCullInfo)
		{
			if (info.lodError < FLT_MAX) { tMax = std::max(tMax, info.lodError); }
		}
		const CutStats q{ EvaluateCut(mesh, tQuarter) };
		const CutStats s16{ EvaluateCut(mesh, tSixteenth) };
		const CutStats c{ EvaluateCut(mesh, tMax) };
		Retention r{};
		r.atTrunkQuarter = q.leafArea / lod0.leafArea;
		r.atTrunkSixteenth = s16.leafArea / lod0.leafArea;
		r.atCoarsest = c.leafArea / lod0.leafArea;
		std::printf("[foliage-m0][%s] lod0: trunkTri=%u leafTri=%u leafArea=%.3f clusters=%u\n",
			label, lod0.trunkTriangles, lod0.leafTriangles, lod0.leafArea, lod0.clusters);
		std::printf("[foliage-m0][%s] trunk 1/4  (T=%.4f): trunkTri=%u leafTri=%u leafArea=%.1f%% clusters=%u\n",
			label, tQuarter, q.trunkTriangles, q.leafTriangles, r.atTrunkQuarter * 100.0, q.clusters);
		std::printf("[foliage-m0][%s] trunk 1/16 (T=%.4f): trunkTri=%u leafTri=%u leafArea=%.1f%% clusters=%u\n",
			label, tSixteenth, s16.trunkTriangles, s16.leafTriangles, r.atTrunkSixteenth * 100.0, s16.clusters);
		std::printf("[foliage-m0][%s] coarsest   (T=%.4f): trunkTri=%u leafTri=%u leafArea=%.1f%% clusters=%u\n",
			label, tMax, c.trunkTriangles, c.leafTriangles, r.atCoarsest * 100.0, c.clusters);
		return r;
	}
}

TEST(FoliageMeshletTest, DefaultSimplificationDropsLeavesAtCoarseCuts)
{
	// M0 の計測(1): 従来簡約(Prune 有)。葉が消えることを「記録」する(= 植生に既定簡約を使えない根拠)。
	RenderMeshData mesh{ MakeSyntheticTree(/*leafCount*/ 6000, /*leafSize*/ 0.18f, /*seed*/ 7u) };
	BuildMeshlets(mesh);
	ASSERT_FALSE(mesh.meshletCullInfo.empty());
	const Retention r{ MeasureLeafRetention(mesh, "default") };
	// M0 実測(2026-09-06): 孤立 quad は段階的に細らず、最粗段で一気に 0.4% へ消える(Prune の有無は無関係 =
	// 辺縮約そのものの性質)。中間段は 100% のまま = 「全部あるか、全部無いか」の二択になる。
	EXPECT_LT(r.atCoarsest, 0.1) << "既定簡約でも葉が残った = 簡約器の挙動が変わった(M5 の前提を再確認)";
}

namespace
{
	// IEEE binary16 → float(テスト用デコード。cook 側 FloatToHalfCook と対称)。
	[[nodiscard]] float HalfToFloat(uint16_t h)
	{
		const uint32_t sign{ static_cast<uint32_t>(h & 0x8000u) << 16 };
		uint32_t exponent{ static_cast<uint32_t>((h >> 10) & 0x1Fu) };
		uint32_t mantissa{ static_cast<uint32_t>(h & 0x3FFu) };
		uint32_t bits;
		if (exponent == 0)
		{
			if (mantissa == 0) { bits = sign; }
			else
			{
				exponent = 127 - 15 + 1;
				while ((mantissa & 0x400u) == 0) { mantissa <<= 1; --exponent; }
				mantissa &= 0x3FFu;
				bits = sign | (exponent << 23) | (mantissa << 13);
			}
		}
		else if (exponent == 31) { bits = sign | 0x7F800000u | (mantissa << 13); }
		else { bits = sign | ((exponent + 127 - 15) << 23) | (mantissa << 13); }
		float f;
		std::memcpy(&f, &bits, sizeof(f));
		return f;
	}
}

TEST(FoliageMeshletTest, AggregateModeBuildsFoliageVertexStream)
{
	// M3: 植生頂点ストリーム = 葉(小さな非連結要素)は kind 1 + 要素重心へのオフセット、幹(連結面)は kind 0。
	constexpr uint32_t kLeafCount{ 500 };
	RenderMeshData mesh{ MakeSyntheticTree(kLeafCount, 0.18f, 11u) };
	const uint32_t trunkVertexCount{ static_cast<uint32_t>(mesh.vertices.size()) - kLeafCount * 4u };
	BuildMeshlets(mesh, MeshletBuildOptions{ .aggregateGeometry = true });
	ASSERT_EQ(mesh.foliageVertices.size(), mesh.vertices.size());

	for (uint32_t v = 0; v < trunkVertexCount; ++v)
	{
		EXPECT_EQ(mesh.foliageVertices[v].kind, 0u) << "trunk vertex " << v;
	}
	// 元の葉 quad: 4 頂点の pivot(位置 + オフセット)は一致し、quad の重心に等しい。
	uint32_t checked{ 0 };
	for (uint32_t leaf = 0; leaf < kLeafCount; ++leaf)
	{
		const uint32_t base{ trunkVertexCount + leaf * 4u };
		float centroid[3]{};
		for (uint32_t c = 0; c < 4; ++c)
		{
			for (int axis = 0; axis < 3; ++axis) { centroid[axis] += mesh.vertices[base + c].position[axis] * 0.25f; }
		}
		for (uint32_t c = 0; c < 4; ++c)
		{
			const FoliageVertexData& f{ mesh.foliageVertices[base + c] };
			ASSERT_EQ(f.kind, 1u) << "leaf " << leaf << " corner " << c;
			for (int axis = 0; axis < 3; ++axis)
			{
				const float pivot{ mesh.vertices[base + c].position[axis] + HalfToFloat(f.pivotOffsetHalf[axis]) };
				EXPECT_NEAR(pivot, centroid[axis], 0.004f) << "leaf " << leaf << " corner " << c << " axis " << axis;
			}
			EXPECT_EQ(f.phase, mesh.foliageVertices[base].phase); // 同一要素は同一位相
		}
		++checked;
	}
	EXPECT_EQ(checked, kLeafCount);
	// 統合四角形(末尾に追加された頂点)も葉。
	const uint32_t originalCount{ trunkVertexCount + kLeafCount * 4u };
	ASSERT_GT(mesh.vertices.size(), originalCount);
	for (size_t v = originalCount; v < mesh.vertices.size(); ++v)
	{
		EXPECT_EQ(mesh.foliageVertices[v].kind, 1u) << "merged vertex " << v;
	}
}

// 頂点を動かす簡約(MeshletBuildOptions::vertexUpdateFromLevel。MeshletCookQuality.md §16)は集合体の経路では使わない
// (統合四角形と植生頂点ストリームが頂点の並びを前提にする)。指定しても指定しない cook とバイト一致する = 集合体の経路は
// 頂点を動かす簡約にも、足した頂点を詰める後処理にも入らない。
TEST(FoliageMeshletTest, AggregateModeIgnoresVertexUpdate)
{
	RenderMeshData plain{ MakeSyntheticTree(2000, 0.18f, 5u) };
	RenderMeshData updated{ plain };
	BuildMeshlets(plain, MeshletBuildOptions{ .aggregateGeometry = true });
	MeshletBuildOptions options{ .aggregateGeometry = true };
	options.vertexUpdateFromLevel = 1;
	BuildMeshlets(updated, options);
	ASSERT_EQ(updated.vertices.size(), plain.vertices.size());
	EXPECT_EQ(0, std::memcmp(updated.vertices.data(), plain.vertices.data(), plain.vertices.size() * sizeof(StaticMeshVertex)));
	ASSERT_EQ(updated.meshlets.size(), plain.meshlets.size());
	EXPECT_EQ(0, std::memcmp(updated.meshlets.data(), plain.meshlets.data(), plain.meshlets.size() * sizeof(StaticMeshMeshlet)));
	EXPECT_EQ(updated.meshletVertices, plain.meshletVertices);
	EXPECT_EQ(updated.meshletTriangles, plain.meshletTriangles);
	ASSERT_EQ(updated.foliageVertices.size(), plain.foliageVertices.size());
}

// 属性の取り直し(MeshletBuildOptions::attributeResolve。MeshletCookQuality.md §18)も集合体の経路では使わない(頂点を足さない)。
// 指定しても指定しない cook とバイト一致する。
TEST(FoliageMeshletTest, AggregateModeIgnoresAttributeResolve)
{
	for (const MeshletAttributeResolve mode : { MeshletAttributeResolve::Point, MeshletAttributeResolve::Fit })
	{
		RenderMeshData plain{ MakeSyntheticTree(2000, 0.18f, 5u) };
		RenderMeshData resolved{ plain };
		BuildMeshlets(plain, MeshletBuildOptions{ .aggregateGeometry = true });
		MeshletBuildOptions options{ .aggregateGeometry = true };
		options.attributeResolve = mode;
		BuildMeshlets(resolved, options);
		ASSERT_EQ(resolved.vertices.size(), plain.vertices.size());
		EXPECT_EQ(0, std::memcmp(resolved.vertices.data(), plain.vertices.data(), plain.vertices.size() * sizeof(StaticMeshVertex)));
		ASSERT_EQ(resolved.meshlets.size(), plain.meshlets.size());
		EXPECT_EQ(0, std::memcmp(resolved.meshlets.data(), plain.meshlets.data(), plain.meshlets.size() * sizeof(StaticMeshMeshlet)));
		EXPECT_EQ(resolved.meshletVertices, plain.meshletVertices);
		EXPECT_EQ(resolved.meshletTriangles, plain.meshletTriangles);
	}
}

TEST(FoliageMeshletTest, AggregateModeReducesLeavesGradually)
{
	// 統合は段ごとに要素数を半減する = cut 閾値を上げると葉の三角形数が単調に減り、面積は保たれる。
	RenderMeshData mesh{ MakeSyntheticTree(6000, 0.18f, 7u) };
	BuildMeshlets(mesh, MeshletBuildOptions{ .aggregateGeometry = true });
	const CutStats lod0{ EvaluateCut(mesh, 0.0f) };
	uint32_t previousLeafTriangles{ lod0.leafTriangles };
	uint32_t distinctSteps{ 0 };
	for (const float t : { 0.05f, 0.1f, 0.2f, 0.4f, 0.8f, 1.6f, 3.2f, 6.4f, 12.8f, 25.6f })
	{
		const CutStats s{ EvaluateCut(mesh, t) };
		std::printf("[foliage-m5][aggregate] T=%.2f: trunkTri=%u leafTri=%u leafArea=%.1f%% clusters=%u\n",
			t, s.trunkTriangles, s.leafTriangles, s.leafArea / lod0.leafArea * 100.0, s.clusters);
		EXPECT_LE(s.leafTriangles, previousLeafTriangles) << "閾値を上げたのに葉の三角形が増えた(T=" << t << ")";
		EXPECT_GT(s.leafArea / lod0.leafArea, 0.75);
		EXPECT_LT(s.leafArea / lod0.leafArea, 1.25);
		if (s.leafTriangles < previousLeafTriangles)
		{
			++distinctSteps;
		}
		previousLeafTriangles = s.leafTriangles;
	}
	EXPECT_GE(distinctSteps, 4u) << "葉の LOD 段が少なすぎる(統合が段階的に効いていない)";
}

TEST(FoliageMeshletTest, AggregateModeKeepsLeafAreaAtCoarseCuts)
{
	// M0 の計測(2)→ M5 の受け入れ条件: 集合体モードでは葉の総面積が粗い cut でも保たれる。
	RenderMeshData mesh{ MakeSyntheticTree(6000, 0.18f, 7u) };
	BuildMeshlets(mesh, MeshletBuildOptions{ .aggregateGeometry = true });
	ASSERT_FALSE(mesh.meshletCullInfo.empty());
	const Retention r{ MeasureLeafRetention(mesh, "aggregate") };
	const MeshletDagMetrics metrics{ ComputeMeshletDagMetrics(mesh) };
	std::printf("[foliage-m0][aggregate] dag: lod0=%u dag=%u roots=%u tiny=%u coarseFill=%.2f\n",
		metrics.lod0MeshletCount, metrics.dagMeshletCount, metrics.rootClusterCount,
		metrics.tinyMeshletCount, metrics.coarseFillRate);

	// 面積保存の受け入れ: 幹が 1/4・1/16 に粗くなった cut で葉面積 ±25% 以内、最粗でも半分以上。
	EXPECT_GT(r.atTrunkQuarter, 0.75);
	EXPECT_LT(r.atTrunkQuarter, 1.25);
	EXPECT_GT(r.atTrunkSixteenth, 0.75);
	EXPECT_LT(r.atTrunkSixteenth, 1.25);
	EXPECT_GT(r.atCoarsest, 0.5);
	// 三角形数は実際に減っている(面積を保つだけで簡約していない、を弾く)。
	const CutStats lod0{ EvaluateCut(mesh, 0.0f) };
	float tMax{ 0.0f };
	for (const MeshletCullInfo& info : mesh.meshletCullInfo)
	{
		if (info.lodError < FLT_MAX) { tMax = std::max(tMax, info.lodError); }
	}
	const CutStats coarsest{ EvaluateCut(mesh, tMax) };
	EXPECT_LT(coarsest.leafTriangles * 4, lod0.leafTriangles) << "葉の三角形が 1/4 未満まで減っていない";
}

// 集合体の簡約は粗い段で頂点を足し、足した後の AABB で量子化定数が決まる。その最終の定数で描く形を境界が覆う
// (Docs/Design/MeshletRevision.md A1)。
TEST(FoliageMeshletTest, AggregateBoundsContainDecodedTriangles)
{
	RenderMeshData mesh{ MakeSyntheticTree(700, 0.18f, 23u) };
	const size_t sourceVertexCount{ mesh.vertices.size() };
	BuildMeshlets(mesh, MeshletBuildOptions{ .aggregateGeometry = true });
	ASSERT_FALSE(mesh.meshlets.empty());
	ASSERT_GT(mesh.vertices.size(), sourceVertexCount) << "粗い段の統合頂点が足されていない(テストの前提)";
	const zen::test::MeshletBoundsAudit audit{ zen::test::AuditMeshletBounds(mesh) };
	EXPECT_EQ(audit.verticesOutsideSphere, 0u) << "最大 " << audit.maxSphereExcess << " m";
	EXPECT_EQ(audit.coneCulledFrontFacing, 0u);
	EXPECT_EQ(audit.lodSpheresNotNested, 0u);
	EXPECT_EQ(audit.lodSharedValueMismatch, 0u);
	EXPECT_EQ(audit.verticesOutsideInstanceSphere, 0u);
	EXPECT_LE(audit.maxDrawnDeviation, static_cast<double>(audit.quantizationSlack));
}
