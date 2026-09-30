#include "TestPaths.h" // FindSandboxCookedDir(exe 相対)
#include <ZnMeshCook/RenderMesh.h>
#include <ZnMeshCook/MeshCook.products.generated.h> // ProductTraits<MeshProduct>::kVersion(stale の判定)
#include <ZnAsset/AssetFile.h>
#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>

// cook 済み実アセット(Sandbox の Intermediate/Cooked)の meshlet/LOD 不変条件を監査する。
// GPU カリング/ラスタは cook データの整合(範囲・ローカル index・LOD 単調性)を前提にしており、
// 実データがそれを破っていれば実機だけで壊れる(合成メッシュのテストでは出ない)。
// Cooked ディレクトリが無い環境(CI 等)は SKIP。
namespace zen::test
{
	TEST(MeshletCookedAssetAudit, AllCookedMeshesSatisfyInvariants)
	{
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() }; // exe 相対(CWD 非依存)
		if (cookedDir.empty())
		{
			GTEST_SKIP() << "Cooked ディレクトリなし";
		}

		uint32_t meshCount{ 0 };
		uint32_t meshletMeshCount{ 0 };
		uint32_t pagedMeshCount{ 0 };
		uint32_t staleCount{ 0 };
		for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator{ cookedDir })
		{
			if (entry.path().extension() != L".znasset")
			{
				continue;
			}
			const std::string name{ entry.path().filename().string() };
			const std::u8string path{ entry.path().u8string() };
			// 型はヘッダで確かめる(メッシュ以外 = マテリアル/テクスチャは対象外)。メッシュなのに読めないのは失敗
			// (版が違う = 再 cook 待ちの stale だけは数えて報告する)。
			const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path.c_str()) };
			if (!header || header->assetTypeId != AssetTypeIds::kStaticMesh)
			{
				continue;
			}
			if (header->schemaVersion != ProductTraits<MeshProduct>::kVersion)
			{
				++staleCount;
				continue;
			}
			LoadedRenderMesh loaded{};
			if (!ReadMeshAssetFile(path.c_str(), loaded))
			{
				ADD_FAILURE() << name << ": 現行の版なのに復号できない(形式の不整合・破損・CAS 欠落)";
				continue;
			}
			++meshCount;
			if (loaded.view.streaming.paged)
			{
				// ページ化メッシュ: 読み手の検証(ReadMeshAssetFile)を通った上で、根のクラスタが根ブロックの中を指すことを確かめる。
				++pagedMeshCount;
				const MeshStreamingView& streaming{ loaded.view.streaming };
				const auto* headers{ reinterpret_cast<const StaticMeshMeshlet*>(streaming.rootBlock.data() + streaming.root.meshletViewOffset) };
				const uint64_t rootElements{ (streaming.rootBlock.size() - streaming.root.meshletViewOffset) / 4u };
				for (uint32_t c = 0; c < streaming.rootClusterCount; ++c)
				{
					const uint32_t vertexCount{ headers[c].counts & 0xFFu };
					const uint32_t triCount{ (headers[c].counts >> 8) & 0xFFu };
					ASSERT_GT(triCount, 0u) << name << " root cluster " << c;
					ASSERT_LE(uint64_t{ headers[c].vertexOffset } + vertexCount, rootElements) << name << " root cluster " << c;
					ASSERT_LE(uint64_t{ headers[c].triangleOffset } + triCount, rootElements) << name << " root cluster " << c;
				}
				EXPECT_GT(streaming.pages.size(), 0u) << name;
				continue;
			}
			RenderMeshData mesh{};
			ASSERT_TRUE(ReadMeshAssetFile(path.c_str(), mesh)) << name;
			if (mesh.meshletLods.empty())
			{
				ADD_FAILURE() << name << ": meshlet なし(v1 のまま=再クック漏れ)";
				continue;
			}
			++meshletMeshCount;

			// LOD 範囲: 連結・昇順・全域被覆・誤差が単調非減少。
			uint32_t expectedOffset{ 0 };
			float previousError{ -1.0f };
			for (const StaticMeshMeshletLod& lod : mesh.meshletLods)
			{
				EXPECT_EQ(lod.meshletOffset, expectedOffset) << name << ": LOD 範囲が非連結";
				EXPECT_GT(lod.meshletCount, 0u) << name;
				EXPECT_GE(lod.error, previousError) << name << ": LOD 誤差が単調でない";
				previousError = lod.error;
				expectedOffset += lod.meshletCount;
			}
			// v2(DAG 無し)は LOD 範囲がフラット配列全域を被覆する。v3(クラスタ DAG)は meshletLods が
			// LOD0 単一エントリで、粗クラスタは meshlets 末尾に追記される(RenderMesh.h の v3 仕様)ため
			// 「LOD 範囲 ⊆ 配列」+「cullInfo が全 meshlet と並列」を検証する。
			if (mesh.meshletCullInfo.empty())
			{
				EXPECT_EQ(expectedOffset, mesh.meshlets.size()) << name << ": LOD 範囲がフラット配列と不一致";
			}
			else
			{
				EXPECT_LE(expectedOffset, mesh.meshlets.size()) << name << ": LOD 範囲が配列を超過";
				EXPECT_EQ(mesh.meshletCullInfo.size(), mesh.meshlets.size()) << name << ": cullInfo が並列でない";
			}

			uint32_t maxSlot{ 0 };
			for (const StaticMeshSubMesh& subMesh : mesh.subMeshes)
			{
				maxSlot = (std::max)(maxSlot, subMesh.materialSlot);
			}

			for (size_t m = 0; m < mesh.meshlets.size(); ++m)
			{
				const StaticMeshMeshlet& meshlet{ mesh.meshlets[m] };
				const uint32_t vertexCount{ meshlet.counts & 0xFF };
				const uint32_t triCount{ (meshlet.counts >> 8) & 0xFF };
				const uint32_t slot{ meshlet.counts >> 16 };
				ASSERT_GT(triCount, 0u) << name << " meshlet " << m;
				ASSERT_LE(vertexCount, kMeshletMaxVertices) << name << " meshlet " << m;
				ASSERT_LE(triCount, kMeshletMaxTriangles) << name << " meshlet " << m;
				ASSERT_LE(slot, maxSlot) << name << " meshlet " << m << ": materialSlot 範囲外";
				ASSERT_LE(static_cast<size_t>(meshlet.vertexOffset) + vertexCount, mesh.meshletVertices.size())
					<< name << " meshlet " << m;
				ASSERT_LE(static_cast<size_t>(meshlet.triangleOffset) + triCount, mesh.meshletTriangles.size())
					<< name << " meshlet " << m;
				for (uint32_t t = 0; t < triCount; ++t)
				{
					const uint32_t packed{ mesh.meshletTriangles[meshlet.triangleOffset + t] };
					ASSERT_EQ(packed >> 24, 0u) << name << " meshlet " << m;
					ASSERT_LT(packed & 0xFF, vertexCount) << name << " meshlet " << m;
					ASSERT_LT((packed >> 8) & 0xFF, vertexCount) << name << " meshlet " << m;
					ASSERT_LT((packed >> 16) & 0xFF, vertexCount) << name << " meshlet " << m;
				}
				for (uint32_t v = 0; v < vertexCount; ++v)
				{
					ASSERT_LT(mesh.meshletVertices[meshlet.vertexOffset + v], mesh.vertices.size())
						<< name << " meshlet " << m;
				}
			}
		}
		std::printf("[audit] cooked meshes=%u (meshlet 付き=%u / ページ化=%u / 版違い=%u)\n",
			meshCount, meshletMeshCount, pagedMeshCount, staleCount);
		if (meshCount == 0)
		{
			// 現行の版のメッシュが 0 = 版の変更直後でキャッシュが全部 stale(次のエディタ起動の cook-on-resolve で
			// 再生成される)。読めない現行版のメッシュは上で失敗にしているので、ここは本当に「まだ無い」だけ。
			GTEST_SKIP() << "現行の版の cooked メッシュなし(版違い " << staleCount << " 件 = 再 cook 待ち)";
		}
		EXPECT_GT(meshletMeshCount + pagedMeshCount, 0u) << "meshlet 付き cooked メッシュが 1 つも無い";
	}
}
