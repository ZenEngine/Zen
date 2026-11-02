#include <cstdint>
#include <gtest/gtest.h>

#include <ZnMeshCook/MeshStreamingLayout.h>
#include <ZnMeshCook/MeshVertexPack.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnAsset/AssetFile.h>
#include <ZenTesting/TempDirectory.h>
#include "MeshletBoundsTestUtil.h"
#include "TestPaths.h" // FindSandboxCookedDir(exe 相対)
#include <ZnMeshCook/MeshCook.products.generated.h> // ProductTraits<MeshProduct>::kVersion

#include <cmath>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <random>
#include <string>
#include <vector>

// クラスタの遮蔽の箱(cook 側。Docs/Design/RenderPipeline.md §2-1-h「クラスタの箱による遮蔽の判定」)。
// 判定(8 隅の投影)の純関数は VisBufferRasterMathCpuTest の MeshletCullMathCpuTest、GPU の判定は MeshletVisBufferTest。
using namespace zen;

namespace
{
	// 起伏のある平面グリッド(DAG が数段できる密度で使う。1 サブメッシュ)。原点を offset だけずらせる(遠い座標の確かめ)。
	RenderMeshData MakeWavyGrid(const uint32_t cells, const float amplitude, const float offset)
	{
		RenderMeshData mesh{};
		for (uint32_t z = 0; z <= cells; ++z)
		{
			for (uint32_t x = 0; x <= cells; ++x)
			{
				StaticMeshVertex v{};
				v.position[0] = offset + static_cast<float>(x) * 0.25f;
				v.position[1] = amplitude * std::sin(static_cast<float>(x) * 0.7f) * std::cos(static_cast<float>(z) * 0.4f);
				v.position[2] = offset + static_cast<float>(z) * 0.25f;
				v.normal[1] = 1.0f;
				v.uv[0] = static_cast<float>(x) / static_cast<float>(cells);
				v.uv[1] = static_cast<float>(z) / static_cast<float>(cells);
				mesh.vertices.push_back(v);
			}
		}
		const auto at{ [&](uint32_t x, uint32_t z) { return z * (cells + 1) + x; } };
		for (uint32_t z = 0; z < cells; ++z)
		{
			for (uint32_t x = 0; x < cells; ++x)
			{
				mesh.indices.insert(mesh.indices.end(), { at(x, z), at(x, z + 1), at(x + 1, z), at(x + 1, z), at(x, z + 1), at(x + 1, z + 1) });
			}
		}
		mesh.subMeshes.push_back(StaticMeshSubMesh{ .firstIndex = 0, .indexCount = static_cast<uint32_t>(mesh.indices.size()), .materialSlot = 0 });
		mesh.boundsMin = Vector3f{ offset, -amplitude, offset };
		mesh.boundsMax = Vector3f{ offset + static_cast<float>(cells) * 0.25f, amplitude, offset + static_cast<float>(cells) * 0.25f };
		return mesh;
	}

	// 箱が描く頂点(量子化後)を全部含み、格子 1 段(+ 丸め)より緩くないことを数える。
	struct BoxAudit final
	{
		uint32_t boxes{ 0 };
		uint32_t noBox{ 0 };
		uint32_t verticesOutside{ 0 };
		uint32_t looserThanOneStep{ 0 };
	};

	[[nodiscard]] BoxAudit AuditBoxes(const RenderMeshData& mesh)
	{
		BoxAudit audit{};
		const std::vector<float> drawn{ zen::test::DrawnPositionsOf(mesh) };
		EXPECT_EQ(mesh.meshletBoxes.size(), mesh.meshlets.size());
		for (size_t m = 0; m < mesh.meshlets.size() && m < mesh.meshletBoxes.size(); ++m)
		{
			const StaticMeshMeshlet& meshlet{ mesh.meshlets[m] };
			float lo[3];
			float hi[3];
			if (!DecodeMeshletOcclusionBox(meshlet.center, meshlet.radius, mesh.meshletBoxes[m], lo, hi))
			{
				++audit.noBox;
				continue;
			}
			++audit.boxes;
			float vertexLo[3]{ 1e30f, 1e30f, 1e30f };
			float vertexHi[3]{ -1e30f, -1e30f, -1e30f };
			for (uint32_t v = 0; v < (meshlet.counts & 0xFFu); ++v)
			{
				const float* const p{ &drawn[static_cast<size_t>(mesh.meshletVertices[meshlet.vertexOffset + v]) * 3] };
				for (uint32_t axis = 0; axis < 3; ++axis)
				{
					if (p[axis] < lo[axis] || p[axis] > hi[axis])
					{
						++audit.verticesOutside;
					}
					vertexLo[axis] = std::fmin(vertexLo[axis], p[axis]);
					vertexHi[axis] = std::fmax(vertexHi[axis], p[axis]);
				}
			}
			// 1 段 = 2r/255。丸めの確かめで 1 段外へずれる分も許す(2 段 + 相対の丸め)。
			const float step{ 2.0f * meshlet.radius / 255.0f };
			for (uint32_t axis = 0; axis < 3; ++axis)
			{
				const float slack{ 2.0f * step + 1e-6f * (1.0f + std::fabs(meshlet.center[axis]) + meshlet.radius) };
				if (vertexLo[axis] - lo[axis] > slack || hi[axis] - vertexHi[axis] > slack)
				{
					++audit.looserThanOneStep;
				}
			}
		}
		return audit;
	}

	[[nodiscard]] std::vector<char> ReadAll(const std::filesystem::path& path)
	{
		std::ifstream stream{ path, std::ios::binary };
		return std::vector<char>{ std::istreambuf_iterator<char>{ stream }, std::istreambuf_iterator<char>{} };
	}
}

// 復号した箱が点を全部含み、格子 1 段の精度で締まる(乱数の点群・球はその点群を包む)。
TEST(MeshletOcclusionBoxTest, BoxContainsPointsAndIsTight)
{
	std::mt19937 rng{ 12345u };
	std::uniform_real_distribution<float> unit{ -1.0f, 1.0f };
	for (uint32_t trial = 0; trial < 500; ++trial)
	{
		const float scale{ std::pow(10.0f, unit(rng) * 3.0f) };
		const float offset{ unit(rng) * 1000.0f };
		std::vector<float> points{};
		const uint32_t count{ 1u + trial % 40u };
		for (uint32_t i = 0; i < count * 3; ++i)
		{
			// 軸ごとに広がりを変える(細い箱も作る)。
			const float spread{ (i % 3) == (trial % 3) ? 0.01f : 1.0f };
			points.push_back(offset + unit(rng) * scale * spread);
		}
		float center[3]{};
		for (uint32_t axis = 0; axis < 3; ++axis)
		{
			float lo{ 1e30f };
			float hi{ -1e30f };
			for (size_t i = axis; i < points.size(); i += 3)
			{
				lo = std::fmin(lo, points[i]);
				hi = std::fmax(hi, points[i]);
			}
			center[axis] = 0.5f * (lo + hi);
		}
		double radiusSq{ 0.0 };
		for (size_t i = 0; i < points.size(); i += 3)
		{
			double d{ 0.0 };
			for (uint32_t axis = 0; axis < 3; ++axis)
			{
				const double delta{ static_cast<double>(points[i + axis]) - center[axis] };
				d += delta * delta;
			}
			radiusSq = std::fmax(radiusSq, d);
		}
		const float radius{ std::nextafter(static_cast<float>(std::sqrt(radiusSq)), 1e30f) };
		const MeshletOcclusionBox box{ BuildMeshletOcclusionBox(center, radius, Span<const float>{ points.data(), points.size() }) };
		float lo[3];
		float hi[3];
		ASSERT_TRUE(DecodeMeshletOcclusionBox(center, radius, box, lo, hi)) << "trial " << trial;
		EXPECT_EQ(box.maxYz >> 16, 0u) << "予約の bit は 0";
		for (size_t i = 0; i < points.size(); ++i)
		{
			const uint32_t axis{ static_cast<uint32_t>(i % 3) };
			EXPECT_LE(lo[axis], points[i]) << "trial " << trial;
			EXPECT_GE(hi[axis], points[i]) << "trial " << trial;
		}
	}
}

// 表せない・退化した入力: 球の外の点 = 箱なし、半径 0 の 1 点 = 中心の点の箱、点なし = 箱なし。
TEST(MeshletOcclusionBoxTest, DegenerateInputs)
{
	const float center[3]{ 1.0f, 2.0f, 3.0f };
	float lo[3];
	float hi[3];
	const float outside[3]{ 1.0f, 2.0f, 5.0f }; // z が c + r を超える
	EXPECT_FALSE(DecodeMeshletOcclusionBox(center, 1.0f, BuildMeshletOcclusionBox(center, 1.0f, Span<const float>{ outside, 3 }), lo, hi));
	EXPECT_FALSE(DecodeMeshletOcclusionBox(center, 1.0f, BuildMeshletOcclusionBox(center, 1.0f, Span<const float>{}), lo, hi));
	const MeshletOcclusionBox point{ BuildMeshletOcclusionBox(center, 0.0f, Span<const float>{ center, 3 }) };
	ASSERT_TRUE(DecodeMeshletOcclusionBox(center, 0.0f, point, lo, hi));
	for (uint32_t axis = 0; axis < 3; ++axis)
	{
		EXPECT_EQ(lo[axis], center[axis]);
		EXPECT_EQ(hi[axis], center[axis]);
	}
	EXPECT_FALSE(DecodeMeshletOcclusionBox(center, 1.0f, kMeshletNoOcclusionBox, lo, hi));
}

// cook: 全クラスタに箱があり、描く頂点(量子化後)を全部含み、格子 1 段の精度。原点から遠いメッシュでも同じ。決定的。
TEST(MeshletOcclusionBoxTest, CookedBoxesContainDrawnVerticesAndAreDeterministic)
{
	for (const float offset : { 0.0f, 20000.0f })
	{
		RenderMeshData mesh{ MakeWavyGrid(96, 1.5f, offset) };
		BuildMeshlets(mesh);
		ASSERT_FALSE(mesh.meshlets.empty());
		ASSERT_EQ(mesh.meshletCullInfo.size(), mesh.meshlets.size()) << "DAG を持つ";
		const BoxAudit audit{ AuditBoxes(mesh) };
		EXPECT_EQ(audit.noBox, 0u) << "offset " << offset;
		EXPECT_EQ(audit.verticesOutside, 0u) << "offset " << offset;
		EXPECT_EQ(audit.looserThanOneStep, 0u) << "offset " << offset;
		EXPECT_EQ(audit.boxes, mesh.meshlets.size());

		RenderMeshData again{ MakeWavyGrid(96, 1.5f, offset) };
		BuildMeshlets(again);
		ASSERT_EQ(again.meshletBoxes.size(), mesh.meshletBoxes.size());
		EXPECT_EQ(std::memcmp(again.meshletBoxes.data(), mesh.meshletBoxes.data(), mesh.meshletBoxes.size() * sizeof(MeshletOcclusionBox)), 0)
			<< "cook は決定的";
	}
}

// 非ページ化: 書き出し → 読み込みで箱が一致する。箱を持たない(古い cook と同じ = 行が空)メッシュは箱なしで読め、他の行はバイト一致。
TEST(MeshletOcclusionBoxTest, NonPagedRoundTripAndMissingBoxesReadAsNone)
{
	RenderMeshData mesh{ MakeWavyGrid(48, 1.0f, 0.0f) };
	BuildMeshlets(mesh);
	ASSERT_EQ(mesh.meshletBoxes.size(), mesh.meshlets.size());
	const zen::test::TempDirectory scratch{ "ZenMeshletOcclusionBox" };
	const std::filesystem::path withBoxes{ scratch / "with.znasset" };
	const std::filesystem::path withoutBoxes{ scratch / "without.znasset" };
	const Guid guid{ Guid::Generate() };
	MeshWriteOptions flat{};
	flat.enableStreaming = false; // 非ページ化の形式(ページ化は PagedLayoutPlacesBoxesInRootAndKeepsPages)
	ASSERT_TRUE(WriteMeshAssetFile(withBoxes.u8string().c_str(), guid, mesh, flat));
	RenderMeshData stripped{ mesh };
	stripped.meshletBoxes.clear();
	ASSERT_TRUE(WriteMeshAssetFile(withoutBoxes.u8string().c_str(), guid, stripped, flat));

	LoadedRenderMesh loaded{};
	ASSERT_TRUE(ReadMeshAssetFile(withBoxes.u8string().c_str(), loaded));
	ASSERT_EQ(loaded.view.meshletBoxes.size(), mesh.meshletBoxes.size());
	EXPECT_EQ(std::memcmp(loaded.view.meshletBoxes.data(), mesh.meshletBoxes.data(), mesh.meshletBoxes.size() * sizeof(MeshletOcclusionBox)), 0);
	loaded.EvictRenderBulk();
	EXPECT_TRUE(loaded.view.meshletBoxes.empty()) << "箱は描画グループ(evict で消える)";

	LoadedRenderMesh none{};
	ASSERT_TRUE(ReadMeshAssetFile(withoutBoxes.u8string().c_str(), none));
	EXPECT_TRUE(none.view.meshletBoxes.empty());
	EXPECT_EQ(none.view.meshlets.size(), mesh.meshlets.size());

	// 箱の行以外は同じ(箱は他のデータを変えない)。ファイル全体の大きさの差 = 箱のバイト数。
	const std::optional<AssetFileHeader> a{ ReadAssetFileHeader(withBoxes.u8string().c_str()) };
	const std::optional<AssetFileHeader> b{ ReadAssetFileHeader(withoutBoxes.u8string().c_str()) };
	ASSERT_TRUE(a.has_value() && b.has_value());
	ASSERT_EQ(a->bulkChunks.size(), mesh_bulk::kCount);
	ASSERT_EQ(b->bulkChunks.size(), mesh_bulk::kCount);
	EXPECT_EQ(a->bulkChunks[mesh_bulk::kMeshletBoxes].rawSize, mesh.meshletBoxes.size() * sizeof(MeshletOcclusionBox));
	EXPECT_EQ(b->bulkChunks[mesh_bulk::kMeshletBoxes].rawSize, 0u);
	for (uint32_t row = 0; row < mesh_bulk::kCount; ++row)
	{
		if (row != mesh_bulk::kMeshletBoxes)
		{
			EXPECT_EQ(a->bulkChunks[row].rawSize, b->bulkChunks[row].rawSize) << "row " << row;
		}
	}
	EXPECT_EQ(std::filesystem::file_size(withBoxes) - std::filesystem::file_size(withoutBoxes), mesh.meshletBoxes.size() * sizeof(MeshletOcclusionBox));
	// 箱の行そのものが無い古い形式(bulk 15 行 = 箱を足す前の writer と同じ)も読め、箱なし・他の描画データは同じ。
	{
		AssetFileHeader oldHeader{ *a };
		std::vector<std::byte> payload{};
		ASSERT_TRUE(ReadAssetPayload(withBoxes.u8string().c_str(), oldHeader, payload));
		std::vector<std::vector<std::byte>> rows(mesh_bulk::kMeshletBoxes);
		std::vector<Span<const std::byte>> spans{};
		for (uint32_t row = 0; row < mesh_bulk::kMeshletBoxes; ++row)
		{
			ASSERT_TRUE(ReadAssetBulkChunk(withBoxes.u8string().c_str(), a->bulkChunks[row], rows[row])) << "row " << row;
			spans.push_back(Span<const std::byte>{ rows[row].data(), rows[row].size() });
		}
		const std::filesystem::path oldFile{ scratch / "old15.znasset" };
		ASSERT_TRUE(SaveAssetFile(oldFile.u8string().c_str(), oldHeader, Span<const std::byte>{ payload.data(), payload.size() },
			Span<const Span<const std::byte>>{ spans.data(), spans.size() }));
		const std::optional<AssetFileHeader> oldRead{ ReadAssetFileHeader(oldFile.u8string().c_str()) };
		ASSERT_TRUE(oldRead.has_value());
		ASSERT_EQ(oldRead->bulkChunks.size(), mesh_bulk::kMeshletBoxes) << "前提: 箱の行が無い(15 行)";
		LoadedRenderMesh old{};
		ASSERT_TRUE(ReadMeshAssetFile(oldFile.u8string().c_str(), old)) << "箱の行が無い古い cook が読めない";
		EXPECT_TRUE(old.view.meshletBoxes.empty());
		ASSERT_EQ(old.view.meshlets.size(), mesh.meshlets.size());
		EXPECT_EQ(std::memcmp(old.view.meshlets.data(), mesh.meshlets.data(), mesh.meshlets.size() * sizeof(StaticMeshMeshlet)), 0);
		ASSERT_EQ(old.view.meshletCullInfo.size(), mesh.meshletCullInfo.size());
		EXPECT_EQ(old.view.meshletHierarchy.size(), mesh.meshletHierarchy.size());
	}
	// 同じ入力の書き出しはバイト一致(決定性)。
	const std::filesystem::path again{ scratch / "again.znasset" };
	ASSERT_TRUE(WriteMeshAssetFile(again.u8string().c_str(), guid, mesh, flat));
	EXPECT_EQ(ReadAll(again), ReadAll(withBoxes));
}

// ページ化: 箱は根ブロックのヘッダの直後に新しいクラスタ番号の順で入り、ヘッダの bit1 が立つ。ページ本体・ページ表・依存は
// 箱なしの並びとバイト一致(箱はページ分けを変えない)。読み込んだ view の箱も一致する。
TEST(MeshletOcclusionBoxTest, PagedLayoutPlacesBoxesInRootAndKeepsPages)
{
	RenderMeshData mesh{ MakeWavyGrid(128, 2.0f, 0.0f) };
	BuildMeshlets(mesh);
	ASSERT_EQ(mesh.meshletBoxes.size(), mesh.meshlets.size());
	MeshStreamingBuildOptions options{};
	options.rootBudgetBytes = 8u * 1024u;
	std::string error;
	MeshStreamingLayout layout{};
	ASSERT_TRUE(BuildMeshStreamingLayout(mesh, options, layout, &error)) << error;
	ASSERT_TRUE(layout.paged);
	ASSERT_GT(layout.pages.size(), 2u);
	RenderMeshData stripped{ mesh };
	stripped.meshletBoxes.clear();
	MeshStreamingLayout plain{};
	ASSERT_TRUE(BuildMeshStreamingLayout(stripped, options, plain, &error)) << error;

	// 並び: 箱の区画の分だけクラスタデータが後ろへ。ページは同じ。
	EXPECT_EQ(plain.root.clusterDataOffset, plain.root.streamHeaderOffset + 16u);
	EXPECT_EQ(uint64_t{ layout.root.clusterDataOffset }, uint64_t{ layout.root.streamHeaderOffset } + 16u
		+ MeshletOcclusionBoxSectionBytes(layout.clusterCount));
	EXPECT_EQ(layout.rootBlock.size() - plain.rootBlock.size(), MeshletOcclusionBoxSectionBytes(layout.clusterCount));
	EXPECT_EQ(layout.pageData, plain.pageData) << "ページ本体は箱の有無で変わらない";
	ASSERT_EQ(layout.pages.size(), plain.pages.size());
	EXPECT_EQ(std::memcmp(layout.pages.data(), plain.pages.data(), layout.pages.size() * sizeof(MeshStreamingPage)), 0);
	EXPECT_EQ(layout.dependencies, plain.dependencies);
	EXPECT_EQ(layout.sourceClusterOf, plain.sourceClusterOf);
	EXPECT_TRUE(ValidateMeshStreamingRootLayout(layout.root, layout.clusterCount, layout.rootBlock.size(), true));
	EXPECT_TRUE(ValidateMeshStreamingRootLayout(plain.root, plain.clusterCount, plain.rootBlock.size(), false));
	EXPECT_FALSE(ValidateMeshStreamingRootLayout(plain.root, plain.clusterCount, plain.rootBlock.size(), true));

	// ヘッダの flags と箱の中身(新しい番号の順)。
	uint32_t flags{ 0 };
	std::memcpy(&flags, layout.rootBlock.data() + layout.root.streamHeaderOffset + 12u, sizeof(flags));
	EXPECT_EQ(flags, kMeshStreamingHeaderFlagPaged | kMeshStreamingHeaderFlagClusterBoxes | kMeshStreamingHeaderFlagLeafMarker);
	std::memcpy(&flags, plain.rootBlock.data() + plain.root.streamHeaderOffset + 12u, sizeof(flags));
	EXPECT_EQ(flags, kMeshStreamingHeaderFlagPaged | kMeshStreamingHeaderFlagLeafMarker);
	const auto* const boxes{ reinterpret_cast<const MeshletOcclusionBox*>(layout.rootBlock.data() + layout.root.streamHeaderOffset + 16u) };
	ASSERT_EQ(layout.sourceClusterOf.size(), layout.clusterCount);
	for (uint32_t n = 0; n < layout.clusterCount; ++n)
	{
		const MeshletOcclusionBox& expected{ mesh.meshletBoxes[layout.sourceClusterOf[n]] };
		ASSERT_EQ(std::memcmp(&boxes[n], &expected, sizeof(expected)), 0) << "新しい番号 " << n;
	}

	// 書き出し → 読み込み。
	const zen::test::TempDirectory scratch{ "ZenMeshletOcclusionBoxPaged" };
	const std::filesystem::path file{ scratch / "paged.znasset" };
	const std::filesystem::path plainFile{ scratch / "plain.znasset" };
	MeshWriteOptions writeOptions{};
	writeOptions.enableStreaming = true;
	writeOptions.streamingRootBudgetBytes = options.rootBudgetBytes;
	ASSERT_TRUE(WriteMeshAssetFile(file.u8string().c_str(), Guid::Generate(), mesh, writeOptions));
	ASSERT_TRUE(WriteMeshAssetFile(plainFile.u8string().c_str(), Guid::Generate(), stripped, writeOptions));
	LoadedRenderMesh loaded{};
	ASSERT_TRUE(ReadMeshAssetFile(file.u8string().c_str(), loaded));
	ASSERT_TRUE(loaded.view.streaming.paged);
	ASSERT_EQ(loaded.view.streaming.clusterBoxes.size(), layout.clusterCount);
	EXPECT_EQ(std::memcmp(loaded.view.streaming.clusterBoxes.data(), boxes, layout.clusterCount * sizeof(MeshletOcclusionBox)), 0);
	EXPECT_TRUE(loaded.view.meshletBoxes.empty()) << "ページ化は bulk の行を使わない";
	LoadedRenderMesh plainLoaded{};
	ASSERT_TRUE(ReadMeshAssetFile(plainFile.u8string().c_str(), plainLoaded)) << "箱の無い根ブロック(古い cook と同じ並び)も読める";
	EXPECT_TRUE(plainLoaded.view.streaming.clusterBoxes.empty());
	loaded.EvictRenderBulk();
	EXPECT_TRUE(loaded.view.streaming.clusterBoxes.empty());
}

// 計測用(合否なし。MeshletCookQuality.md §32): cook 済み Sandbox の全メッシュの箱の有無・大きさの増分と、非ページ化メッシュの箱が
// 描く頂点を含むか。動かす: Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=MeshletOcclusionBoxAudit.*
TEST(MeshletOcclusionBoxAudit, DISABLED_CookedBoxSizeAndCoverage)
{
	const std::filesystem::path cookedDir{ zen::test::FindSandboxCookedDir() };
	if (cookedDir.empty())
	{
		GTEST_SKIP() << "Cooked ディレクトリなし";
	}
	uint64_t meshes{ 0 }, stale{ 0 }, paged{ 0 }, flat{ 0 }, withBoxes{ 0 }, withoutBoxes{ 0 };
	uint64_t clusters{ 0 }, noBoxClusters{ 0 }, boxBytes{ 0 }, meshBytes{ 0 }, outside{ 0 }, boxedMeshBytes{ 0 }, boxedClusters{ 0 };
	for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator{ cookedDir })
	{
		if (entry.path().extension() != L".znasset")
		{
			continue;
		}
		const std::u8string path{ entry.path().u8string() };
		const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path.c_str()) };
		if (!header || header->assetTypeId != AssetTypeIds::kStaticMesh)
		{
			continue;
		}
		if (header->schemaVersion != ProductTraits<MeshProduct>::kVersion)
		{
			++stale;
			continue;
		}
		LoadedRenderMesh loaded{};
		if (!ReadMeshAssetFile(path.c_str(), loaded))
		{
			++stale;
			continue;
		}
		++meshes;
		// メッシュの大きさ = ファイル(ヘッダ・payload・inline の bulk)+ CAS の bulk(ページ化の根・ページ・代用形状)。
		uint64_t bytes{ static_cast<uint64_t>(entry.file_size()) };
		for (const BulkChunkRef& chunk : header->bulkChunks)
		{
			if (chunk.kind == BulkChunkKind::ContentHash)
			{
				bytes += chunk.rawSize;
			}
		}
		meshBytes += bytes;
		const RenderMeshView& view{ loaded.view };
		Span<const MeshletOcclusionBox> boxes{};
		uint64_t count{ 0 };
		if (view.streaming.paged)
		{
			++paged;
			count = view.streaming.clusterCount;
			boxes = view.streaming.clusterBoxes;
			boxBytes += boxes.empty() ? 0u : MeshletOcclusionBoxSectionBytes(view.streaming.clusterCount);
		}
		else
		{
			++flat;
			count = view.meshlets.size();
			boxes = view.meshletBoxes;
			boxBytes += boxes.size() * sizeof(MeshletOcclusionBox);
		}
		clusters += count;
		if (boxes.empty())
		{
			++withoutBoxes;
			continue;
		}
		++withBoxes;
		boxedMeshBytes += bytes;
		boxedClusters += count;
		const Span<const StaticMeshMeshlet> headers{ view.streaming.paged
			? Span<const StaticMeshMeshlet>{ reinterpret_cast<const StaticMeshMeshlet*>(view.streaming.rootBlock.data() + view.streaming.root.meshletViewOffset),
				view.streaming.clusterCount }
			: view.meshlets };
		const float quantMin[3]{ view.boundsMin.GetX(), view.boundsMin.GetY(), view.boundsMin.GetZ() };
		const float quantMax[3]{ view.boundsMax.GetX(), view.boundsMax.GetY(), view.boundsMax.GetZ() };
		const MeshVertexQuantization quant{ ComputeMeshVertexQuantization(quantMin, quantMax) };
		for (size_t m = 0; m < headers.size(); ++m)
		{
			float lo[3];
			float hi[3];
			if (!DecodeMeshletOcclusionBox(headers[m].center, headers[m].radius, boxes[m], lo, hi))
			{
				++noBoxClusters;
				continue;
			}
			if (view.streaming.paged)
			{
				continue; // 頂点はページの中(読まない)
			}
			for (uint32_t v = 0; v < (headers[m].counts & 0xFFu); ++v)
			{
				float drawn[3];
				SnapMeshVertexPosition(view.vertices[view.meshletVertices[headers[m].vertexOffset + v]].position, quant, drawn);
				for (uint32_t axis = 0; axis < 3; ++axis)
				{
					outside += (drawn[axis] < lo[axis] || drawn[axis] > hi[axis]) ? 1u : 0u;
				}
			}
		}
	}
	// 増分の割合は箱を持つメッシュだけで(箱を持たない = 古い cook のメッシュは数えない)。
	const double ratio{ boxedMeshBytes > boxBytes ? 100.0 * static_cast<double>(boxBytes) / static_cast<double>(boxedMeshBytes - boxBytes) : 0.0 };
	std::printf("[ClusterBoxAudit] meshes=%" PRIu64 " (paged %" PRIu64 ", flat %" PRIu64 ") stale=%" PRIu64 " withBoxes=%" PRIu64
		" withoutBoxes=%" PRIu64 " clusters=%" PRIu64 " boxedClusters=%" PRIu64 " noBoxClusters=%" PRIu64 " boxBytes=%" PRIu64 " boxedMeshBytes=%" PRIu64
		" ratio=%.4f%% verticesOutside=%" PRIu64 "\n",
		meshes, paged, flat, stale, withBoxes, withoutBoxes, clusters, boxedClusters, noBoxClusters, boxBytes, boxedMeshBytes, ratio, outside);
	EXPECT_EQ(outside, 0u);
}
