#include <cstdint>
#include <gtest/gtest.h>

#include <ZnMeshCook/MeshStreamingLayout.h>
#include <ZnMeshCook/MeshVertexPack.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnAsset/AssetFile.h>
#include <ZenTesting/TempDirectory.h>
#include "MeshletBoundsTestUtil.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <map>
#include <set>
#include <vector>

// メッシュのページ化(Docs/Design/MeshStreaming.md §4)の不変条件。
using namespace zen;

namespace
{
	// 起伏のある平面グリッド(2 サブメッシュ: 前半 slot0 / 後半 slot3)。DAG が十分深くなる密度で使う。
	RenderMeshData MakeGridMesh(const uint32_t cellsX, const uint32_t cellsZ, const float amplitude)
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
		std::vector<uint32_t> front{};
		std::vector<uint32_t> back{};
		for (uint32_t z = 0; z < cellsZ; ++z)
		{
			std::vector<uint32_t>& indices{ z < cellsZ / 2 ? front : back };
			for (uint32_t x = 0; x < cellsX; ++x)
			{
				const uint32_t i00{ vertexAt(x, z) }, i10{ vertexAt(x + 1, z) };
				const uint32_t i01{ vertexAt(x, z + 1) }, i11{ vertexAt(x + 1, z + 1) };
				indices.insert(indices.end(), { i00, i01, i10, i10, i01, i11 });
			}
		}
		mesh.subMeshes.push_back(StaticMeshSubMesh{ .firstIndex = 0, .indexCount = static_cast<uint32_t>(front.size()), .materialSlot = 0 });
		mesh.subMeshes.push_back(StaticMeshSubMesh{
			.firstIndex = static_cast<uint32_t>(front.size()), .indexCount = static_cast<uint32_t>(back.size()), .materialSlot = 3 });
		mesh.indices = std::move(front);
		mesh.indices.insert(mesh.indices.end(), back.begin(), back.end());
		mesh.boundsMin = Vector3f{ 0.0f, -amplitude, 0.0f };
		mesh.boundsMax = Vector3f{ static_cast<float>(cellsX), amplitude, static_cast<float>(cellsZ) };
		return mesh;
	}

	[[nodiscard]] uint32_t AsU32(const float value)
	{
		uint32_t bits;
		std::memcpy(&bits, &value, sizeof(bits));
		return bits;
	}

	// 大きいメッシュをページ化する(根の予算を小さくしてページを多くする)。
	struct PagedFixture final
	{
		RenderMeshData mesh{};
		MeshStreamingLayout layout{};
	};

	[[nodiscard]] PagedFixture MakePaged(const uint32_t cells, const uint32_t rootBudget)
	{
		PagedFixture fixture{};
		fixture.mesh = MakeGridMesh(cells, cells, 2.0f);
		BuildMeshlets(fixture.mesh);
		std::string error;
		MeshStreamingBuildOptions options{};
		options.rootBudgetBytes = rootBudget;
		EXPECT_TRUE(BuildMeshStreamingLayout(fixture.mesh, options, fixture.layout, &error)) << error;
		return fixture;
	}

	[[nodiscard]] std::vector<uint32_t> MapNewToOld(const PagedFixture& fixture)
	{
		EXPECT_EQ(fixture.layout.sourceClusterOf.size(), fixture.layout.clusterCount);
		return fixture.layout.sourceClusterOf;
	}
}

TEST(MeshStreamingLayoutTest, SmallMeshIsNotPaged)
{
	RenderMeshData mesh{ MakeGridMesh(8, 8, 1.0f) };
	BuildMeshlets(mesh);
	MeshStreamingLayout layout{};
	std::string error;
	ASSERT_TRUE(BuildMeshStreamingLayout(mesh, MeshStreamingBuildOptions{}, layout, &error)) << error;
	EXPECT_FALSE(layout.paged); // 全部が根の予算に収まる = 従来の形式
}

TEST(MeshStreamingLayoutTest, PagesAreBoundedContiguousAndDependOnlyOnEarlierPages)
{
	const PagedFixture fixture{ MakePaged(128, 8u * 1024u) };
	const MeshStreamingLayout& layout{ fixture.layout };
	ASSERT_TRUE(layout.paged);
	ASSERT_GT(layout.pages.size(), 4u);
	EXPECT_EQ(layout.clusterCount, fixture.mesh.meshlets.size());

	uint32_t expectedFirst{ layout.rootClusterCount };
	uint32_t expectedOffset{ 0 };
	for (uint32_t p = 0; p < layout.pages.size(); ++p)
	{
		const MeshStreamingPage& page{ layout.pages[p] };
		EXPECT_LE(page.dataSize, kMeshStreamingPageBytes);
		EXPECT_EQ(page.dataOffset, expectedOffset);
		EXPECT_EQ(page.dataOffset % 16u, 0u);
		EXPECT_EQ(page.firstCluster, expectedFirst) << "ページのクラスタは連続し、根 → ページ順に並ぶ";
		EXPECT_EQ(page.vertexDataOffset % 16u, 0u);
		EXPECT_EQ(page.dataSize, page.vertexDataOffset + page.vertexCount * kPackedMeshVertexStride);
		for (uint32_t d = 0; d < page.dependencyCount; ++d)
		{
			EXPECT_LT(layout.dependencies[page.firstDependency + d], p) << "依存は前のページだけ(循環しない)";
		}
		expectedFirst += page.clusterCount;
		expectedOffset += page.dataSize;
	}
	EXPECT_EQ(expectedFirst, layout.clusterCount);
	EXPECT_EQ(expectedOffset, layout.pageData.size());
	EXPECT_EQ(layout.rootBlock.size() % 16u, 0u);
}

TEST(MeshStreamingLayoutTest, CullInfoPagesMatchPlacementAndRootIsUpwardClosed)
{
	const PagedFixture fixture{ MakePaged(128, 8u * 1024u) };
	const MeshStreamingLayout& layout{ fixture.layout };
	ASSERT_TRUE(layout.paged);
	const auto* cull{ reinterpret_cast<const MeshletCullInfo*>(layout.rootBlock.data() + layout.root.cullInfoOffset) };
	uint32_t streamFlags{};
	std::memcpy(&streamFlags, layout.rootBlock.data() + layout.root.streamHeaderOffset + 12u, sizeof(streamFlags));
	ASSERT_NE(streamFlags & kMeshStreamingHeaderFlagLeafMarker, 0u);
	std::vector<uint32_t> pageOfCluster(layout.clusterCount, kMeshStreamingNoPage);
	for (uint32_t p = 0; p < layout.pages.size(); ++p)
	{
		for (uint32_t c = 0; c < layout.pages[p].clusterCount; ++c)
		{
			pageOfCluster[layout.pages[p].firstCluster + c] = p;
		}
	}
	for (uint32_t n = 0; n < layout.clusterCount; ++n)
	{
		EXPECT_EQ(AsU32(cull[n]._pad0), pageOfCluster[n]) << "自分のグループのページ = 置かれたページ(根は NoPage)";
		const uint32_t childPage{ AsU32(cull[n]._pad1) };
		const bool leaf{ fixture.mesh.meshletChildGroup[layout.sourceClusterOf[n]] == kNoMeshletDagGroup };
		EXPECT_EQ(childPage == kMeshStreamingNoChild, leaf) << "LOD0 は根常駐の子と区別される";
		if (childPage != kMeshStreamingNoPage && childPage != kMeshStreamingNoChild)
		{
			ASSERT_LT(childPage, layout.pages.size());
			// 子グループは自分より細かい = 自分のページと同じか後ろのページ(1 ページに隣り合う段が同居しうる)。
			if (pageOfCluster[n] != kMeshStreamingNoPage)
			{
				EXPECT_GE(childPage, pageOfCluster[n]);
			}
		}
	}
	// 上向きに閉じている: ページのクラスタの親(parent*)を持つクラスタは、根か、そのページ以前のページにある。
	// = 各ページの依存は前にしか無い(上のテスト)+ 根のクラスタの子は根かページ(根の中の粗い側は必ず根)。
	for (uint32_t n = 0; n < layout.rootClusterCount; ++n)
	{
		EXPECT_EQ(AsU32(cull[n]._pad0), kMeshStreamingNoPage);
	}
}

TEST(MeshStreamingLayoutTest, PlacedPagesDecodeToTheOriginalTriangles)
{
	const PagedFixture fixture{ MakePaged(96, 8u * 1024u) };
	const MeshStreamingLayout& layout{ fixture.layout };
	ASSERT_TRUE(layout.paged);
	const std::vector<uint32_t> newToOld{ MapNewToOld(fixture) };

	// 実行時と同じ置き方: プール = [根ブロック][…][スロット(64 KB)…]。スロットは逆順に置いて順序に依存しないことを見る。
	const uint64_t slotBase{ (layout.rootBlock.size() + 65535u) / 65536u * 65536u + 65536u };
	std::vector<std::byte> pool(static_cast<size_t>(slotBase + layout.pages.size() * uint64_t{ kMeshStreamingPageBytes }), std::byte{ 0 });
	std::memcpy(pool.data(), layout.rootBlock.data(), layout.rootBlock.size());
	auto* const headers{ reinterpret_cast<StaticMeshMeshlet*>(pool.data() + layout.root.meshletViewOffset) };
	const uint32_t pageCount{ static_cast<uint32_t>(layout.pages.size()) };
	for (uint32_t p = 0; p < pageCount; ++p)
	{
		const MeshStreamingPage& page{ layout.pages[p] };
		const uint64_t slot{ slotBase + uint64_t{ pageCount - 1 - p } * kMeshStreamingPageBytes };
		std::vector<std::byte> bytes(layout.pageData.begin() + page.dataOffset, layout.pageData.begin() + page.dataOffset + page.dataSize);
		ASSERT_TRUE(PatchMeshStreamingPageForSlot(page, slot, bytes, Span<StaticMeshMeshlet>{ headers + page.firstCluster, page.clusterCount }));
		std::memcpy(pool.data() + slot, bytes.data(), bytes.size());
	}

	// リゾルブと同じ読み方(VisBufferResolve.slang FetchTriangle): ヘッダ → 頂点参照 → 頂点 SRV(根ブロック先頭)の 16 B。
	const MeshVertexQuantization quant{ ComputeMeshVertexQuantization(
		std::array<float, 3>{ fixture.mesh.boundsMin.GetX(), fixture.mesh.boundsMin.GetY(), fixture.mesh.boundsMin.GetZ() }.data(),
		std::array<float, 3>{ fixture.mesh.boundsMax.GetX(), fixture.mesh.boundsMax.GetY(), fixture.mesh.boundsMax.GetZ() }.data()) };
	const auto* const meshletView{ reinterpret_cast<const uint32_t*>(pool.data() + layout.root.meshletViewOffset) };
	for (uint32_t n = 0; n < layout.clusterCount; ++n)
	{
		const uint32_t old{ newToOld[n] };
		ASSERT_NE(old, 0xFFFFFFFFu);
		const StaticMeshMeshlet& header{ headers[n] };
		const StaticMeshMeshlet& original{ fixture.mesh.meshlets[old] };
		const uint32_t triangleCount{ (header.counts >> 8) & 0xFFu };
		for (uint32_t t = 0; t < triangleCount; ++t)
		{
			const uint32_t packed{ meshletView[header.triangleOffset + t] };
			const uint32_t originalPacked{ fixture.mesh.meshletTriangles[original.triangleOffset + t] };
			for (uint32_t corner = 0; corner < 3; ++corner)
			{
				const uint32_t local{ (packed >> (corner * 8)) & 0xFFu };
				const uint32_t vertexIndex{ meshletView[header.vertexOffset + local] };
				const std::byte* const got{ pool.data() + kPackedMeshVertexHeaderBytes + uint64_t{ vertexIndex } * kPackedMeshVertexStride };
				const uint32_t originalLocal{ (originalPacked >> (corner * 8)) & 0xFFu };
				const uint32_t originalVertex{ fixture.mesh.meshletVertices[original.vertexOffset + originalLocal] };
				std::array<std::byte, 16> expected{};
				PackMeshVertex(fixture.mesh.vertices[originalVertex], quant, expected.data());
				ASSERT_EQ(std::memcmp(got, expected.data(), 16), 0) << "cluster " << n << " tri " << t << " corner " << corner;
			}
		}
	}
	// 境界(球・コーン・LOD 球・誤差)は並べ替えただけで、元のクラスタの値とビット一致する。元の値は「描く形」を覆っている
	// (= ページ化メッシュの境界も量子化後の頂点を覆う。MeshletRevision.md A1)。
	const auto* const cullInfo{ reinterpret_cast<const MeshletCullInfo*>(pool.data() + layout.root.cullInfoOffset) };
	for (uint32_t n = 0; n < layout.clusterCount; ++n)
	{
		const StaticMeshMeshlet& original{ fixture.mesh.meshlets[newToOld[n]] };
		ASSERT_EQ(std::memcmp(headers[n].center, original.center, sizeof(original.center)), 0) << "cluster " << n;
		ASSERT_EQ(AsU32(headers[n].radius), AsU32(original.radius)) << "cluster " << n;
		ASSERT_EQ(headers[n].coneAxisCutoff, original.coneAxisCutoff) << "cluster " << n;
		const MeshletCullInfo& originalCull{ fixture.mesh.meshletCullInfo[newToOld[n]] };
		ASSERT_EQ(std::memcmp(&cullInfo[n], &originalCull, offsetof(MeshletCullInfo, _pad0)), 0) << "cluster " << n;
	}
	const zen::test::MeshletBoundsAudit audit{ zen::test::AuditMeshletBounds(fixture.mesh) };
	EXPECT_EQ(audit.verticesOutsideSphere, 0u);
	EXPECT_EQ(audit.coneCulledFrontFacing, 0u);
	EXPECT_EQ(audit.lodSpheresNotNested, 0u);
	EXPECT_EQ(audit.lodSharedValueMismatch, 0u);
	EXPECT_EQ(audit.verticesOutsideInstanceSphere, 0u);

	// 頂点ヘッダ(bias/step)は元の量子化と同じ。
	std::array<std::byte, 32> expectedHeader{};
	WriteMeshVertexHeader(expectedHeader.data(), quant);
	EXPECT_EQ(std::memcmp(pool.data(), expectedHeader.data(), 32), 0);
}

TEST(MeshStreamingLayoutTest, FallbackIsAValidCutOfTheDag)
{
	const PagedFixture fixture{ MakePaged(128, 8u * 1024u) };
	const MeshStreamingLayout& layout{ fixture.layout };
	const RenderMeshData& mesh{ fixture.mesh };
	ASSERT_TRUE(layout.paged);
	const std::vector<uint32_t> newToOld{ MapNewToOld(fixture) };

	// 代用形状に入ったクラスタ(元の番号)= 根の集合のうち、子グループが根に無いもの。三角形数で代用形状の index 数と突き合わせる。
	const auto* cull{ reinterpret_cast<const MeshletCullInfo*>(layout.rootBlock.data() + layout.root.cullInfoOffset) };
	std::vector<uint8_t> inFallback(mesh.meshlets.size(), 0);
	uint64_t fallbackTriangles{ 0 };
	for (uint32_t n = 0; n < layout.rootClusterCount; ++n)
	{
		const uint32_t childPage{ AsU32(cull[n]._pad1) };
		const uint32_t old{ newToOld[n] };
		const bool childInRoot{ mesh.meshletChildGroup[old] != kNoMeshletDagGroup && childPage == kMeshStreamingNoPage };
		if (!childInRoot)
		{
			inFallback[old] = 1;
			fallbackTriangles += (mesh.meshlets[old].counts >> 8) & 0xFFu;
		}
	}
	EXPECT_EQ(fallbackTriangles * 3, layout.fallbackIndices.size());
	for (const uint32_t index : layout.fallbackIndices)
	{
		EXPECT_LT(index, layout.fallbackVertexCount);
	}

	// 切り口の検査: LOD0 のどのクラスタから根へ向かうどの鎖も、代用形状とちょうど 1 回交わる。
	// 鎖の 1 歩 = x → x のグループの generated のどれか。到達しうる交差数の集合を DP で求める。
	std::vector<std::set<uint32_t>> hits(mesh.meshlets.size());
	std::vector<uint8_t> done(mesh.meshlets.size(), 0);
	// 粗い側から埋める: generated は必ず members より後に発行される(BuildMeshlets は段ごとに末尾へ追記)ので逆順で足りる。
	for (uint32_t x = static_cast<uint32_t>(mesh.meshlets.size()); x-- > 0;)
	{
		std::set<uint32_t> result;
		const uint32_t group{ mesh.meshletGroup[x] };
		if (group == kNoMeshletDagGroup)
		{
			result.insert(inFallback[x]);
		}
		else
		{
			for (const uint32_t parent : mesh.dagGroups[group].generated)
			{
				ASSERT_GT(parent, x);
				ASSERT_TRUE(done[parent]);
				for (const uint32_t h : hits[parent])
				{
					result.insert(h + inFallback[x]);
				}
			}
		}
		hits[x] = std::move(result);
		done[x] = 1;
	}
	for (uint32_t x = 0; x < mesh.meshlets.size(); ++x)
	{
		if (mesh.meshletChildGroup[x] == kNoMeshletDagGroup) // LOD0
		{
			EXPECT_EQ(hits[x], (std::set<uint32_t>{ 1u })) << "LOD0 cluster " << x;
		}
	}
}

// 代用形状は三角形ごとの slot で分ける(MeshletMultiMaterialClusters.md K7。粗い段のクラスタは材質をまたぐ): 各サブメッシュの代用範囲の三角形数 =
// 代用形状に入ったクラスタの三角形のうち、そのサブメッシュの slot の三角形の数(範囲表で数える)。
TEST(MeshStreamingLayoutTest, FallbackSplitsTrianglesBySlot)
{
	const PagedFixture fixture{ MakePaged(128, 8u * 1024u) };
	const MeshStreamingLayout& layout{ fixture.layout };
	const RenderMeshData& mesh{ fixture.mesh };
	ASSERT_TRUE(layout.paged);
	const std::vector<uint32_t> newToOld{ MapNewToOld(fixture) };
	const auto* cull{ reinterpret_cast<const MeshletCullInfo*>(layout.rootBlock.data() + layout.root.cullInfoOffset) };
	std::map<uint32_t, uint64_t> trianglesOfSlot{};
	uint32_t multiMaterialInFallback{ 0 };
	for (uint32_t n = 0; n < layout.rootClusterCount; ++n)
	{
		const uint32_t old{ newToOld[n] };
		const bool childInRoot{ mesh.meshletChildGroup[old] != kNoMeshletDagGroup && AsU32(cull[n]._pad1) == kMeshStreamingNoPage };
		if (childInRoot)
		{
			continue;
		}
		const StaticMeshMeshlet& meshlet{ mesh.meshlets[old] };
		const uint32_t triangleCount{ (meshlet.counts >> 8) & 0xFFu };
		if (!MeshletIsMultiMaterial(meshlet))
		{
			trianglesOfSlot[MeshletSingleMaterialSlot(meshlet)] += triangleCount;
			continue;
		}
		++multiMaterialInFallback;
		for (uint32_t r = 0; r < MeshletMaterialTableWords(meshlet); ++r)
		{
			const MeshletMaterialRange range{ UnpackMeshletMaterialRange(mesh.meshletTriangles[meshlet.triangleOffset + triangleCount + r]) };
			trianglesOfSlot[range.slot] += range.triangleCount;
		}
	}
	EXPECT_GT(multiMaterialInFallback, 0u) << "前提: 代用形状に材質をまたぐクラスタがある";
	ASSERT_EQ(layout.fallbackRanges.size(), mesh.subMeshes.size());
	for (size_t s = 0; s < mesh.subMeshes.size(); ++s)
	{
		EXPECT_EQ(layout.fallbackRanges[s].materialSlot, mesh.subMeshes[s].materialSlot);
		EXPECT_EQ(uint64_t{ layout.fallbackRanges[s].indexCount }, trianglesOfSlot[mesh.subMeshes[s].materialSlot] * 3) << "サブメッシュ " << s;
	}
}

// ページは多材質クラスタの範囲表を三角形語の直後に運び(F3)、導入時の検査(ValidateMeshStreamingPage)が表の中身を見る(F4-3):
// 正しいページは通り、表の slot を maxSlot より大きくする・範囲を 1 ずらす・maxSlot を下げると拒む。
TEST(MeshStreamingLayoutTest, PageCarriesMaterialTable)
{
	const PagedFixture fixture{ MakePaged(128, 8u * 1024u) };
	const MeshStreamingLayout& layout{ fixture.layout };
	ASSERT_TRUE(layout.paged);
	const auto* headers{ reinterpret_cast<const StaticMeshMeshlet*>(layout.rootBlock.data() + layout.root.meshletViewOffset) };
	uint32_t pagesWithMultiMaterial{ 0 };
	for (uint32_t p = 0; p < layout.pages.size(); ++p)
	{
		const MeshStreamingPage& page{ layout.pages[p] };
		const Span<const StaticMeshMeshlet> pageHeaders{ headers + page.firstCluster, page.clusterCount };
		std::vector<std::byte> bytes(layout.pageData.begin() + page.dataOffset, layout.pageData.begin() + page.dataOffset + page.dataSize);
		ASSERT_TRUE(ValidateMeshStreamingPage(page, bytes, pageHeaders, 3)) << "ページ " << p;
		uint32_t multi{ UINT32_MAX };
		for (uint32_t c = 0; c < page.clusterCount && multi == UINT32_MAX; ++c)
		{
			multi = MeshletIsMultiMaterial(pageHeaders[c]) ? c : UINT32_MAX;
		}
		if (multi == UINT32_MAX)
		{
			continue;
		}
		++pagesWithMultiMaterial;
		EXPECT_FALSE(ValidateMeshStreamingPage(page, bytes, pageHeaders, 2)) << "ページ " << p << ": slot > maxSlot を通した";
		const StaticMeshMeshlet& header{ pageHeaders[multi] };
		const size_t tableByte{ (size_t{ header.triangleOffset } + ((header.counts >> 8) & 0xFFu)) * 4 };
		uint32_t word;
		std::memcpy(&word, bytes.data() + tableByte, 4);
		const MeshletMaterialRange range{ UnpackMeshletMaterialRange(word) };
		for (const MeshletMaterialRange broken : { MeshletMaterialRange{ 4, range.firstTriangle, range.triangleCount },
			MeshletMaterialRange{ range.slot, range.firstTriangle + 1, range.triangleCount } })
		{
			std::vector<std::byte> corrupted{ bytes };
			const uint32_t brokenWord{ PackMeshletMaterialRange(broken) };
			std::memcpy(corrupted.data() + tableByte, &brokenWord, 4);
			EXPECT_FALSE(ValidateMeshStreamingPage(page, corrupted, pageHeaders, 3)) << "ページ " << p << ": 壊した範囲表を通した";
		}
	}
	EXPECT_GT(pagesWithMultiMaterial, 0u) << "前提: 多材質クラスタを含むページがある";
}

// 書き出し → 読み込み(MeshStreaming.md §4.7): ページ化 product は根ブロック・代用形状・ページ表を往復し、ページ本体はロードで読まない
// (CAS のチャンク参照だけを持つ)。LOD0 の頂点/index/メッシュレット群は持たない。物理はそのまま。
TEST(MeshStreamingLayoutTest, PagedProductRoundTripsWithoutReadingPages)
{
	RenderMeshData mesh{ MakeGridMesh(128, 128, 2.0f) };
	mesh.collisionHullPoints = { CollisionHullPoint{ 0.0f, 0.0f, 0.0f }, CollisionHullPoint{ 1.0f, 0.0f, 0.0f },
		CollisionHullPoint{ 0.0f, 1.0f, 0.0f }, CollisionHullPoint{ 0.0f, 0.0f, 1.0f } };
	mesh.collisionHulls = { CollisionHullRange{ .pointOffset = 0, .pointCount = 4 } };
	BuildMeshlets(mesh);
	MeshStreamingLayout expected{};
	MeshStreamingBuildOptions layoutOptions{};
	layoutOptions.rootBudgetBytes = 8u * 1024u;
	ASSERT_TRUE(BuildMeshStreamingLayout(mesh, layoutOptions, expected));
	ASSERT_TRUE(expected.paged);

	const zen::test::TempDirectory scratch{ "ZenMeshStreamingRoundTrip" };
	const std::filesystem::path file{ scratch / "paged.znasset" };
	std::string error;
	MeshWriteOptions writeOptions{};
	writeOptions.enableStreaming = true;
	writeOptions.streamingRootBudgetBytes = 8u * 1024u;
	writeOptions.outError = &error;
	ASSERT_TRUE(WriteMeshAssetFile(file.u8string().c_str(), Guid::Generate(), mesh, writeOptions)) << error;

	LoadedRenderMesh loaded{};
	ASSERT_TRUE(ReadMeshAssetFile(file.u8string().c_str(), loaded));
	const RenderMeshView& view{ loaded.view };
	ASSERT_TRUE(view.streaming.paged);
	EXPECT_TRUE(view.hasRenderData);
	EXPECT_TRUE(view.vertices.empty());
	EXPECT_TRUE(view.indices.empty());
	EXPECT_TRUE(view.meshlets.empty());
	EXPECT_EQ(view.subMeshes.size(), mesh.subMeshes.size());
	EXPECT_EQ(view.collisionHullPoints.size(), 4u) << "物理は描画と別に往復する";

	const MeshStreamingView& streaming{ view.streaming };
	ASSERT_EQ(streaming.rootBlock.size(), expected.rootBlock.size());
	EXPECT_EQ(std::memcmp(streaming.rootBlock.data(), expected.rootBlock.data(), expected.rootBlock.size()), 0);
	ASSERT_EQ(streaming.pages.size(), expected.pages.size());
	for (size_t p = 0; p < expected.pages.size(); ++p)
	{
		EXPECT_EQ(std::memcmp(&streaming.pages[p], &expected.pages[p], sizeof(MeshStreamingPage)), 0) << "page " << p;
	}
	EXPECT_EQ(std::vector<uint32_t>(streaming.dependencies.begin(), streaming.dependencies.end()), expected.dependencies);
	EXPECT_EQ(std::vector<uint32_t>(streaming.fallbackIndices.begin(), streaming.fallbackIndices.end()), expected.fallbackIndices);
	ASSERT_EQ(streaming.fallbackRanges.size(), expected.fallbackRanges.size());
	EXPECT_EQ(streaming.clusterCount, expected.clusterCount);
	EXPECT_EQ(streaming.rootClusterCount, expected.rootClusterCount);
	EXPECT_EQ(streaming.fallbackVertexCount, expected.fallbackVertexCount);
	EXPECT_EQ(streaming.lod0VertexCount, mesh.vertices.size());
	EXPECT_EQ(streaming.lod0TriangleCount * 3u, mesh.indices.size());

	// ページ本体はロードで読まない(CPU の bulk に無い)。チャンク参照から読むと cook の結果と一致する。
	EXPECT_TRUE(loaded.bulk[mesh_bulk::kStreamingPages].empty());
	ASSERT_EQ(loaded.pageChunk.kind, BulkChunkKind::ContentHash);
	EXPECT_EQ(loaded.pageChunk.rawSize, expected.pageData.size());
	EXPECT_EQ(streaming.pageDataSize, expected.pageData.size());
	std::vector<std::byte> pages;
	ASSERT_TRUE(ReadAssetBulkChunk(file.u8string().c_str(), loaded.pageChunk, pages));
	ASSERT_EQ(pages.size(), expected.pageData.size());
	EXPECT_EQ(std::memcmp(pages.data(), expected.pageData.data(), pages.size()), 0);

	// 描画の CPU bulk を解放すると根ブロック・代用形状の span が空になる(ページ表・参照は残る)。
	loaded.EvictRenderBulk();
	EXPECT_TRUE(loaded.view.streaming.rootBlock.empty());
	EXPECT_TRUE(loaded.view.streaming.fallbackIndices.empty());
	EXPECT_EQ(loaded.view.streaming.pages.size(), expected.pages.size());
	EXPECT_EQ(loaded.pageChunk.rawSize, expected.pageData.size());
}

// 壊れたページ化 product は読まない(読み手の検証 = fail-loud)。ここでは CAS のページ本体を消す代わりに、
// ページ表の値を範囲外にした product を書けないので、根ブロックの CAS blob を切り詰めて大きさの不一致を起こす。
TEST(MeshStreamingLayoutTest, TruncatedRootBlockFailsToLoad)
{
	RenderMeshData mesh{ MakeGridMesh(128, 128, 2.0f) };
	BuildMeshlets(mesh);
	const zen::test::TempDirectory scratch{ "ZenMeshStreamingCorrupt" };
	const std::filesystem::path file{ scratch / "paged.znasset" };
	MeshWriteOptions writeOptions{};
	writeOptions.enableStreaming = true;
	writeOptions.streamingRootBudgetBytes = 8u * 1024u;
	ASSERT_TRUE(WriteMeshAssetFile(file.u8string().c_str(), Guid::Generate(), mesh, writeOptions));
	const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(file.u8string().c_str()) };
	ASSERT_TRUE(header.has_value());
	ASSERT_GT(header->bulkChunks.size(), mesh_bulk::kStreamingRoot);
	// CAS のファイル名は内容ハッシュ(cas/ の中で大きさが根ブロックと一致するもの)。
	const BulkChunkRef& rootChunk{ header->bulkChunks[mesh_bulk::kStreamingRoot] };
	bool truncated{ false };
	for (const std::filesystem::directory_entry& entry : std::filesystem::recursive_directory_iterator{ scratch.Path() })
	{
		if (entry.is_regular_file() && entry.path().extension() == ".bin" && entry.file_size() == rootChunk.rawSize)
		{
			std::filesystem::resize_file(entry.path(), rootChunk.rawSize - 16u);
			truncated = true;
		}
	}
	ASSERT_TRUE(truncated);
	LoadedRenderMesh loaded{};
	EXPECT_FALSE(ReadMeshAssetFile(file.u8string().c_str(), loaded));
}

// 根ブロックの区画の検証は 64 bit で行う: 32 bit で足すと折り返して通ってしまう壊れた offset を拒否する。
TEST(MeshStreamingLayoutTest, RootLayoutValidationRejectsWrappedOffsets)
{
	const PagedFixture fixture{ MakePaged(96, 8u * 1024u) };
	const MeshStreamingLayout& layout{ fixture.layout };
	ASSERT_TRUE(layout.paged);
	EXPECT_TRUE(ValidateMeshStreamingRootLayout(layout.root, layout.clusterCount, layout.rootBlock.size(), true));
	// クラスタの遮蔽の箱の区画がある並びを「箱なし」の印で読ませない(ヘッダの bit と並びの食い違い = 破損)。
	EXPECT_FALSE(ValidateMeshStreamingRootLayout(layout.root, layout.clusterCount, layout.rootBlock.size(), false));

	// cullInfo の終端(offset + N*48)が 32 bit で折り返す値。streamHeader = cullInfo + N*48 (mod 2^32) にして 32 bit なら辻褄が合う形。
	MeshStreamingRootLayout wrapped{ layout.root };
	wrapped.cullInfoOffset = 0xFFFFFFC0u;
	wrapped.streamHeaderOffset = static_cast<uint32_t>(uint64_t{ wrapped.cullInfoOffset } + uint64_t{ layout.clusterCount } * sizeof(MeshletCullInfo));
	wrapped.clusterDataOffset = wrapped.streamHeaderOffset + 16u;
	EXPECT_FALSE(ValidateMeshStreamingRootLayout(wrapped, layout.clusterCount, layout.rootBlock.size(), false));

	// 前の不具合そのもの: カリング情報の終端は 64 bit でも一致し、次の streamHeaderOffset + 16 だけが 32 bit で 0 に折り返す形。
	// (クラスタ 1 個・cullInfo = 0xFFFFFFC0・streamHeader = 0xFFFFFFF0・clusterData = 0・頂点 1 個・根 80 B)
	MeshStreamingRootLayout headerWrap{};
	headerWrap.meshletViewOffset = 32u;
	headerWrap.lodsOffset = 64u;
	headerWrap.cullInfoOffset = 0xFFFFFFC0u;
	headerWrap.streamHeaderOffset = 0xFFFFFFF0u;
	headerWrap.clusterDataOffset = 0u;
	headerWrap.vertexDataOffset = 64u;
	headerWrap.vertexCount = 1u;
	EXPECT_FALSE(ValidateMeshStreamingRootLayout(headerWrap, 1u, 80u, false)) << "streamHeaderOffset + 16 の 32 bit 折り返しを通した";

	// 頂点の区画の終端が根ブロックより後ろ。
	MeshStreamingRootLayout tooLong{ layout.root };
	tooLong.vertexCount += 1;
	EXPECT_FALSE(ValidateMeshStreamingRootLayout(tooLong, layout.clusterCount, layout.rootBlock.size(), true));
	// クラスタ数 0。
	EXPECT_FALSE(ValidateMeshStreamingRootLayout(layout.root, 0, layout.rootBlock.size(), true));
}
