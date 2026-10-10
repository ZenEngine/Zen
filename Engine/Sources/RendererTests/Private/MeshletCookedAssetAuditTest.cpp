#include "TestPaths.h" // FindSandboxCookedDir(exe 相対)
#include "MeshletBoundsTestUtil.h"
#include <ZnMeshCook/RenderMesh.h>
#include <ZnMeshCook/MeshCook.products.generated.h> // ProductTraits<MeshProduct>::kVersion(stale の判定)
#include <ZnAsset/AssetFile.h>
#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <array>
#include <cstring>
#include <fstream>
#include <set>
#include <string>
#include <system_error>

// cook 済み実アセット(Sandbox の Intermediate/Cooked)の meshlet/LOD 不変条件を監査する。
// GPU カリング/ラスタは cook データの整合(範囲・ローカル index・LOD 単調性)を前提にしており、
// 実データがそれを破っていれば実機だけで壊れる(合成メッシュのテストでは出ない)。
// Cooked ディレクトリが無い環境(CI 等)は SKIP。
namespace zen::test
{
	namespace
	{
		// アセットファイル(.znasset)の封筒の先頭 32B = "ZNAS" + … + アセットの GUID(+16 から 16B)。
		// root 以下の全アセットの GUID を集める(Intermediate / Saved は見ない = cooked 自身を数えない)。
		void CollectSourceAssetGuids(const std::filesystem::path& root, std::set<std::array<char, 16>>& out)
		{
			std::error_code ec;
			if (!std::filesystem::is_directory(root, ec))
			{
				return;
			}
			for (std::filesystem::recursive_directory_iterator it{ root, std::filesystem::directory_options::skip_permission_denied, ec };
				!ec && it != std::filesystem::recursive_directory_iterator{}; it.increment(ec))
			{
				if (it->is_directory(ec))
				{
					const std::wstring folder{ it->path().filename().wstring() };
					if (folder == L"Intermediate" || folder == L"Saved")
					{
						it.disable_recursion_pending();
					}
					continue;
				}
				if (it->path().extension() != L".znasset")
				{
					continue;
				}
				std::ifstream file{ it->path(), std::ios::binary };
				char head[32]{};
				if (!file.read(head, sizeof(head)) || std::memcmp(head, "ZNAS", 4) != 0)
				{
					continue;
				}
				std::array<char, 16> guid{};
				std::memcpy(guid.data(), head + 16, guid.size());
				out.insert(guid);
			}
		}
	}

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
		// 境界(球・コーン)の値は cook し直すまで古いまま(形式の版は同じ)。元アセットのある cooked はすべて検査する
		// (= 再 cook 漏れは失敗になる)。元アセットがもう無い cooked(取り込み直し・削除で残った孤児。どこからも参照できない)は
		// 再 cook のしようがないので、件数を出して境界の検査から外す。判定は内容(GUID の有無)だけで、時刻は見ない。
		std::set<std::array<char, 16>> sourceGuids{};
		{
			// cookedDir = <プロジェクト>/Intermediate/Cooked。プロジェクトの下と、その上位にある Engine の内容を集める。
			const std::filesystem::path projectDir{ cookedDir.parent_path().parent_path() };
			CollectSourceAssetGuids(projectDir, sourceGuids);
			for (std::filesystem::path dir{ projectDir.parent_path() }; !dir.empty() && dir != dir.parent_path(); dir = dir.parent_path())
			{
				std::error_code ec;
				if (std::filesystem::is_directory(dir / L"Engine" / L"Shaders", ec))
				{
					CollectSourceAssetGuids(dir / L"Engine" / L"Content", sourceGuids);
					CollectSourceAssetGuids(dir / L"Engine" / L"Assets", sourceGuids);
					CollectSourceAssetGuids(dir / L"Engine" / L"Plugins", sourceGuids);
					break;
				}
			}
		}
		ASSERT_FALSE(sourceGuids.empty()) << "元アセットが 1 つも見つからない(プロジェクトの場所の推定が外れている): " << cookedDir.string();
		uint32_t boundsAuditedCount{ 0 };
		uint32_t orphanCount{ 0 };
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

			// 境界は GPU が描く形(量子化 → 復号した頂点)を覆う(Docs/Design/MeshletRevision.md A1)。
			// DAG のグループ構造は書き出されないので、ここで見るのは球・コーン・インスタンス球。
			std::array<char, 16> assetGuid{};
			static_assert(sizeof(header->assetGuid) == 16);
			std::memcpy(assetGuid.data(), &header->assetGuid, assetGuid.size());
			if (!sourceGuids.contains(assetGuid))
			{
				++orphanCount;
				continue;
			}
			++boundsAuditedCount;
			const MeshletBoundsAudit bounds{ AuditMeshletBounds(mesh) };
			EXPECT_EQ(bounds.verticesOutsideSphere, 0u) << name << ": 描く頂点がクラスタ球の外(最大 " << bounds.maxSphereExcess << " m)";
			EXPECT_EQ(bounds.coneCulledFrontFacing, 0u) << name << ": コーン判定が表向きの三角形を持つクラスタを捨てる";
			EXPECT_EQ(bounds.verticesOutsideInstanceSphere, 0u) << name << ": 描く頂点がインスタンス球の外";
		}
		std::printf("[audit] cooked meshes=%u (meshlet 付き=%u / ページ化=%u / 版違い=%u) 境界の検査=%u / 元アセット無し(孤児)=%u\n",
			meshCount, meshletMeshCount, pagedMeshCount, staleCount, boundsAuditedCount, orphanCount);
		if (meshCount == 0)
		{
			// 現行の版のメッシュが 0 = 版の変更直後でキャッシュが全部 stale(次のエディタ起動の cook-on-resolve で
			// 再生成される)。読めない現行版のメッシュは上で失敗にしているので、ここは本当に「まだ無い」だけ。
			GTEST_SKIP() << "現行の版の cooked メッシュなし(版違い " << staleCount << " 件 = 再 cook 待ち)";
		}
		EXPECT_GT(meshletMeshCount + pagedMeshCount, 0u) << "meshlet 付き cooked メッシュが 1 つも無い";
		if (meshletMeshCount > 0)
		{
			EXPECT_GT(boundsAuditedCount, 0u) << "境界を検査できた cooked メッシュが 1 つも無い(全部が元アセット無し)";
		}
	}

	// 計測(合否なし・opt-in): cook 済みメッシュのクラスタ数・根のクラスタ数・階層カリングの木の大きさの合計を出す。cook のアルゴリズムを
	// 変えたとき(クラスタ分割・簡約の退避など)の前後比較と、木を既定オフで常駐させる費用(MeshletHierarchyCull.md §6)の根拠。
	// 動かす: Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=MeshletCookedAssetAudit.DISABLED_CookedMeshStatistics
	TEST(MeshletCookedAssetAudit, DISABLED_CookedMeshStatistics)
	{
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		if (cookedDir.empty())
		{
			GTEST_SKIP() << "Cooked ディレクトリなし";
		}
		uint64_t meshes{ 0 }, pagedMeshes{ 0 }, clusters{ 0 }, lod0Clusters{ 0 }, rootClusters{ 0 }, tinyClusters{ 0 };
		uint64_t triangles{ 0 }, lod0Triangles{ 0 }, rootTriangles{ 0 };
		uint64_t hierarchyBytes{ 0 }, pagedHierarchyBytes{ 0 }, pagedRootBytes{ 0 }, meshesWithHierarchy{ 0 };
		for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator{ cookedDir })
		{
			if (entry.path().extension() != L".znasset")
			{
				continue;
			}
			const std::u8string path{ entry.path().u8string() };
			const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path.c_str()) };
			if (!header || header->assetTypeId != AssetTypeIds::kStaticMesh || header->schemaVersion != ProductTraits<MeshProduct>::kVersion)
			{
				continue;
			}
			LoadedRenderMesh loaded{};
			if (!ReadMeshAssetFile(path.c_str(), loaded))
			{
				continue;
			}
			++meshes;
			const uint64_t treeBytes{ loaded.view.meshletHierarchy.size() * sizeof(uint32_t) };
			hierarchyBytes += treeBytes;
			meshesWithHierarchy += treeBytes > 0 ? 1u : 0u;
			if (loaded.view.streaming.paged)
			{
				++pagedMeshes;
				pagedHierarchyBytes += treeBytes;
				pagedRootBytes += loaded.view.streaming.rootBlock.size();
				clusters += loaded.view.streaming.clusterCount;
				continue; // クラスタの表は根ブロック + ページに分かれる(数だけ)
			}
			RenderMeshData mesh{};
			if (!ReadMeshAssetFile(path.c_str(), mesh))
			{
				continue;
			}
			clusters += mesh.meshlets.size();
			lod0Clusters += mesh.meshletLods.empty() ? 0u : mesh.meshletLods.front().meshletCount;
			for (size_t m = 0; m < mesh.meshlets.size(); ++m)
			{
				const uint64_t triCount{ (mesh.meshlets[m].counts >> 8) & 0xFFu };
				triangles += triCount;
				tinyClusters += triCount < 16 ? 1u : 0u;
				if (!mesh.meshletLods.empty() && m < mesh.meshletLods.front().meshletCount)
				{
					lod0Triangles += triCount;
				}
				if (m < mesh.meshletCullInfo.size() && mesh.meshletCullInfo[m].parentError > 1.0e30f)
				{
					++rootClusters;
					rootTriangles += triCount;
				}
			}
		}
		std::printf("[cookstats] meshes=%llu (paged %llu, 木あり %llu) clusters=%llu (LOD0 %llu, root %llu, tiny<16 %llu) "
			"triangles=%llu (LOD0 %llu, root %llu) hierarchyBytes=%llu (paged %llu) pagedRootBytes=%llu\n",
			static_cast<unsigned long long>(meshes), static_cast<unsigned long long>(pagedMeshes), static_cast<unsigned long long>(meshesWithHierarchy),
			static_cast<unsigned long long>(clusters), static_cast<unsigned long long>(lod0Clusters), static_cast<unsigned long long>(rootClusters),
			static_cast<unsigned long long>(tinyClusters), static_cast<unsigned long long>(triangles), static_cast<unsigned long long>(lod0Triangles),
			static_cast<unsigned long long>(rootTriangles), static_cast<unsigned long long>(hierarchyBytes),
			static_cast<unsigned long long>(pagedHierarchyBytes), static_cast<unsigned long long>(pagedRootBytes));
	}
}
