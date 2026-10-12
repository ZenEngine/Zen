#include "TestPaths.h" // FindSandboxCookedDir(exe 相対)
#include <ZnMeshCook/ClusterPartition.h>
#include "MeshletBoundsTestUtil.h"
#include <ZnMeshCook/RenderMesh.h>
#include <ZnMeshCook/MeshCook.products.generated.h> // ProductTraits<MeshProduct>::kVersion(stale の判定)
#include <ZnAsset/AssetFile.h>
#include <ZnCore/Misc/ThirdPartyWarnings.h>
ZEN_THIRD_PARTY_INCLUDES_START
#include <meshoptimizer.h>
ZEN_THIRD_PARTY_INCLUDES_END
#include <cfloat>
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
#include <cmath>
#include <optional>
#include <vector>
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
	namespace
	{
		// 1 クラスタ分の診断行(cook 済みのクラスタヘッダ + cullInfo から。ページ化でも非ページ化でも同じ形)。
		struct ClusterDiag final
		{
			uint32_t triangles{ 0 };
			float lodError{ 0.0f };
			float lodRadius{ 0.0f };
			float lodCenter[3]{ 0.0f, 0.0f, 0.0f };
			float parentError{ 0.0f };
			float parentRadius{ 0.0f };
			float parentCenter[3]{ 0.0f, 0.0f, 0.0f };
		};

		// MeshletCullMath.slang の ProjectClusterErrorPx と同じ式(距離は球面まで)。
		[[nodiscard]] float ProjectErrorPx(const float* cameraPos, const float lodScale, const float* center, const float radius, const float error)
		{
			const float dx{ center[0] - cameraPos[0] };
			const float dy{ center[1] - cameraPos[1] };
			const float dz{ center[2] - cameraPos[2] };
			const float distance{ (std::max)(std::sqrt(dx * dx + dy * dy + dz * dz) - radius, 1.0e-3f) };
			return error * lodScale / distance;
		}

		// 1 メッシュの DAG の診断: 誤差の帯(log2)ごとのクラスタ数・三角形数と、カメラをメッシュの境界の中心から距離 D に置いたときに
		// 切り口(自分 ≤ T < 親)が選ぶクラスタ・三角形数、その内訳(根 / 親の誤差が T を超える / 親の球にカメラが入る)。
		void DumpDagDiagnostics(const char* label, const std::vector<ClusterDiag>& clusters, const float* boundsMin, const float* boundsMax,
			const uint32_t lod0Triangles)
		{
			constexpr float kLodScale{ 0.5f * 1080.0f * 1.7777f }; // c01: 1080p・縦 fov 58.7°(m11 = 1 / tan(29.36°))
			constexpr float kThreshold{ 1.0f };
			uint64_t totalTriangles{ 0 }, rootTriangles{ 0 }, rootClusters{ 0 }, lod0Clusters{ 0 };
			std::array<uint64_t, 24> bandClusters{};
			std::array<uint64_t, 24> bandTriangles{};
			for (const ClusterDiag& c : clusters)
			{
				totalTriangles += c.triangles;
				const bool root{ c.parentError > 1.0e30f };
				rootClusters += root ? 1u : 0u;
				rootTriangles += root ? c.triangles : 0u;
				lod0Clusters += c.lodError == 0.0f ? 1u : 0u;
				// 帯: 0 = 誤差 0(LOD0)、k = 2^(k-13) m 以上 2^(k-12) m 未満(帯 1 = 2^-12 m 未満 … 帯 13 = 1 m 以上 2 m 未満)。
				uint32_t band{ 0 };
				if (c.lodError > 0.0f)
				{
					band = static_cast<uint32_t>(std::clamp(static_cast<int32_t>(std::floor(std::log2(c.lodError))) + 13, 1, 23));
				}
				bandClusters[band] += 1;
				bandTriangles[band] += c.triangles;
			}
			const float size[3]{ boundsMax[0] - boundsMin[0], boundsMax[1] - boundsMin[1], boundsMax[2] - boundsMin[2] };
			std::printf("[dagdiag] %s bounds %.2f x %.2f x %.2f m | clusters %zu (LOD0 %llu, root %llu) triangles %llu (LOD0 %u, root %llu)\n",
				label, size[0], size[1], size[2], clusters.size(), static_cast<uint64_t>(lod0Clusters),
				static_cast<uint64_t>(rootClusters), static_cast<uint64_t>(totalTriangles), lod0Triangles,
				static_cast<uint64_t>(rootTriangles));
			std::printf("[dagdiag]   error bands (clusters/triangles):");
			for (uint32_t b = 0; b < 24; ++b)
			{
				if (bandClusters[b] == 0)
				{
					continue;
				}
				if (b == 0)
				{
					std::printf(" [0]=%llu/%llu", static_cast<uint64_t>(bandClusters[b]), static_cast<uint64_t>(bandTriangles[b]));
				}
				else
				{
					std::printf(" [%.4gm]=%llu/%llu", std::exp2(static_cast<float>(static_cast<int32_t>(b) - 13)),
						static_cast<uint64_t>(bandClusters[b]), static_cast<uint64_t>(bandTriangles[b]));
				}
			}
			std::printf("\n");
			const float center[3]{ (boundsMin[0] + boundsMax[0]) * 0.5f, (boundsMin[1] + boundsMax[1]) * 0.5f, (boundsMin[2] + boundsMax[2]) * 0.5f };
			for (const float distance : { 5.0f, 10.0f, 20.0f, 40.0f, 80.0f })
			{
				// カメラ = 中心から -Z 方向(壁の正面側とは限らない。球の相対関係だけを見る)。
				const float cameraPos[3]{ center[0], center[1], center[2] - (size[2] * 0.5f + distance) };
				uint64_t chosenClusters{ 0 }, chosenTriangles{ 0 }, chosenRoot{ 0 }, chosenRootTriangles{ 0 }, parentInside{ 0 };
				double sumParentPx{ 0.0 }, sumRd{ 0.0 };
				uint64_t parentSamples{ 0 };
				for (const ClusterDiag& c : clusters)
				{
					const bool root{ c.parentError > 1.0e30f };
					const float selfPx{ ProjectErrorPx(cameraPos, kLodScale, c.lodCenter, c.lodRadius, c.lodError) };
					const float parentPx{ root ? 0.0f : ProjectErrorPx(cameraPos, kLodScale, c.parentCenter, c.parentRadius, c.parentError) };
					if (!(selfPx <= kThreshold && (root || parentPx > kThreshold)))
					{
						continue;
					}
					++chosenClusters;
					chosenTriangles += c.triangles;
					if (root)
					{
						++chosenRoot;
						chosenRootTriangles += c.triangles;
						continue;
					}
					const float dx{ c.parentCenter[0] - cameraPos[0] };
					const float dy{ c.parentCenter[1] - cameraPos[1] };
					const float dz{ c.parentCenter[2] - cameraPos[2] };
					const float d{ std::sqrt(dx * dx + dy * dy + dz * dz) };
					parentInside += d <= c.parentRadius ? 1u : 0u;
					sumParentPx += parentPx;
					sumRd += d > 0.0f ? c.parentRadius / d : 1.0f;
					++parentSamples;
				}
				std::printf("[dagdiag]   D=%4.0fm: chosen %llu clusters / %llu tris (root %llu / %llu) | parent px avg %.2f, r/d avg %.2f, camera inside parent sphere %llu\n",
					distance, static_cast<uint64_t>(chosenClusters), static_cast<uint64_t>(chosenTriangles),
					static_cast<uint64_t>(chosenRoot), static_cast<uint64_t>(chosenRootTriangles),
					parentSamples > 0 ? sumParentPx / static_cast<double>(parentSamples) : 0.0,
					parentSamples > 0 ? sumRd / static_cast<double>(parentSamples) : 0.0, static_cast<uint64_t>(parentInside));
			}
		}

		[[nodiscard]] std::string GuidHexOf(const std::filesystem::path& path)
		{
			std::ifstream file{ path, std::ios::binary };
			unsigned char head[32]{};
			if (!file.read(reinterpret_cast<char*>(head), sizeof(head)))
			{
				return {};
			}
			std::string hex{};
			for (uint32_t i = 16; i < 32; ++i)
			{
				char buf[4]{};
				std::snprintf(buf, sizeof(buf), "%02x", head[i]);
				hex += buf;
			}
			return hex;
		}
	}

	// 三角形数の大きいメッシュ(ページ化 / 非ページ化それぞれ上位)の DAG を診断する(計測用。合否なし)。
	// 出力の GUID から元アセットの名前を引く: Content 以下の .znasset の先頭 32B の [16..32) が同じもの。
	// 簡約器そのものの比較(DAG を通さない): 大きい plain メッシュの LOD0 に meshoptimizer の簡約(位置だけ)と QEM(位置だけ)を同じ
	// 三角形数で掛け、両方向の標本距離(MeshletCookQuality.md §7 の python 比較と同じ尺度)を並べる。実装の品質と DAG 側の要因を分ける。
	TEST(MeshletCookedAssetAudit, DISABLED_QuadricVsMeshoptOnLargestMeshes)
	{
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		if (cookedDir.empty())
		{
			GTEST_SKIP() << "Sandbox の cooked ディレクトリが無い";
		}
		struct Entry final
		{
			std::filesystem::path path{};
			uint64_t lod0Triangles{ 0 };
		};
		std::vector<Entry> entries{};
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
			if (!ReadMeshAssetFile(path.c_str(), loaded) || loaded.view.streaming.paged)
			{
				continue;
			}
			entries.push_back(Entry{ entry.path(), loaded.view.indices.size() / 3 });
		}
		std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.lod0Triangles > b.lod0Triangles; });
		entries.resize(std::min<size_t>(entries.size(), 1));
		for (const Entry& e : entries)
		{
			RenderMeshData mesh{};
			const std::u8string path{ e.path.u8string() };
			ASSERT_TRUE(ReadMeshAssetFile(path.c_str(), mesh));
			const std::vector<uint32_t> input{ mesh.indices };
			std::printf("[simpcmp] %s LOD0 triangles %zu vertices %zu\n", GuidHexOf(e.path).c_str(), input.size() / 3, mesh.vertices.size());
			for (const float ratio : { 0.0625f, 0.015625f })
			{
				const size_t target{ std::max<size_t>(3, static_cast<size_t>(static_cast<float>(input.size()) * ratio) / 3 * 3) };
				// meshoptimizer(位置だけ)
				std::vector<uint32_t> viaMeshopt(input.size());
				float meshoptError{ 0.0f };
				const size_t count{ meshopt_simplify(viaMeshopt.data(), input.data(), input.size(), &mesh.vertices[0].position[0], mesh.vertices.size(),
					sizeof(StaticMeshVertex), target, FLT_MAX, meshopt_SimplifyErrorAbsolute, &meshoptError) };
				viaMeshopt.resize(count);
				// QEM(位置だけ = 重み 0)。頂点が足されるのでコピーに掛ける。
				RenderMeshData copy{ mesh };
				std::vector<uint32_t> remap(copy.vertices.size());
				meshopt_generatePositionRemap(remap.data(), &copy.vertices[0].position[0], copy.vertices.size(), sizeof(StaticMeshVertex));
				float qemError{ 0.0f };
				const std::vector<uint32_t> viaQem{ SimplifyQuadricIndices(copy, remap, {}, input, std::vector<float>(5, 0.0f), target, &qemError) };
				// 標本距離は Python 側(P99・平均)で測る: 入力と両方の出力を OBJ に書く(一時ディレクトリ zen_simpcmp)。
				const std::filesystem::path outDir{ std::filesystem::temp_directory_path() / "zen_simpcmp" };
				std::filesystem::create_directories(outDir);
				const auto writeObj = [&](const RenderMeshData& source, const std::vector<uint32_t>& tris, const std::string& name)
				{
					std::ofstream out{ outDir / name };
					for (const StaticMeshVertex& v : source.vertices)
					{
						out << "v " << v.position[0] << ' ' << v.position[1] << ' ' << v.position[2] << '\n';
					}
					for (size_t i = 0; i + 2 < tris.size(); i += 3)
					{
						out << "f " << tris[i] + 1 << ' ' << tris[i + 1] + 1 << ' ' << tris[i + 2] + 1 << '\n';
					}
				};
				const std::string stem{ GuidHexOf(e.path).substr(0, 8) + "_" + std::to_string(target / 3) };
				if (ratio == 0.0625f)
				{
					writeObj(mesh, input, GuidHexOf(e.path).substr(0, 8) + "_input.obj");
				}
				writeObj(mesh, viaMeshopt, stem + "_meshopt.obj");
				writeObj(copy, viaQem, stem + "_qem.obj");
				std::printf("[simpcmp]   ratio %g target %zu | meshopt faces %zu err %.4g | qem faces %zu err %.4g appended %zu -> %s\n",
					ratio, target / 3, viaMeshopt.size() / 3, meshoptError, viaQem.size() / 3, qemError, copy.vertices.size() - mesh.vertices.size(),
					outDir.string().c_str());
			}
		}
	}

	// サブメッシュ境界の固定が根に占める割合(MeshletCookQuality.md §8 末尾。マテリアル横断クラスタの効果の見積もり)。
	// plain(非ページ化)メッシュだけ: サブメッシュ数、LOD0 の位置のうち複数のサブメッシュが使う位置(= 全段で固定)の割合、
	// 根のクラスタ / 三角形と、そのうち固定した位置を 1 つでも持つ根(境界が簡約を止めた候補)。
	TEST(MeshletCookedAssetAudit, DISABLED_SubmeshBoundaryShareOfRoots)
	{
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		if (cookedDir.empty())
		{
			GTEST_SKIP() << "Sandbox の cooked ディレクトリが無い";
		}
		uint64_t meshesSingle{ 0 }, meshesMulti{ 0 };
		uint64_t rootTrisSingle{ 0 }, rootTrisMulti{ 0 }, rootTrisMultiTouching{ 0 }, rootClustersMulti{ 0 }, rootClustersMultiTouching{ 0 };
		uint64_t lod0TrisSingle{ 0 }, lod0TrisMulti{ 0 }, sharedPositions{ 0 }, totalPositions{ 0 };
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
			if (!ReadMeshAssetFile(path.c_str(), loaded) || loaded.view.streaming.paged)
			{
				continue;
			}
			RenderMeshData mesh{};
			if (!ReadMeshAssetFile(path.c_str(), mesh) || mesh.meshletCullInfo.size() != mesh.meshlets.size())
			{
				continue;
			}
			std::vector<uint32_t> remap(mesh.vertices.size());
			meshopt_generatePositionRemap(remap.data(), &mesh.vertices[0].position[0], mesh.vertices.size(), sizeof(StaticMeshVertex));
			// 位置ごとに使うサブメッシュ(0 = 未使用、それ以外 = 番号 + 1、複数なら shared)。
			std::vector<uint32_t> owner(mesh.vertices.size(), 0);
			std::vector<unsigned char> shared(mesh.vertices.size(), 0);
			for (size_t sm = 0; sm < mesh.subMeshes.size(); ++sm)
			{
				const StaticMeshSubMesh& subMesh{ mesh.subMeshes[sm] };
				for (uint32_t i = 0; i < subMesh.indexCount; ++i)
				{
					const uint32_t canonical{ remap[mesh.indices[subMesh.firstIndex + i]] };
					if (owner[canonical] != 0 && owner[canonical] != static_cast<uint32_t>(sm) + 1)
					{
						shared[canonical] = 1;
					}
					owner[canonical] = static_cast<uint32_t>(sm) + 1;
				}
			}
			uint64_t positions{ 0 }, sharedHere{ 0 };
			for (size_t v = 0; v < mesh.vertices.size(); ++v)
			{
				if (remap[v] == v && owner[v] != 0)
				{
					++positions;
					sharedHere += shared[v];
				}
			}
			const bool multi{ mesh.subMeshes.size() > 1 };
			(multi ? meshesMulti : meshesSingle) += 1;
			(multi ? lod0TrisMulti : lod0TrisSingle) += mesh.indices.size() / 3;
			totalPositions += positions;
			sharedPositions += sharedHere;
			uint64_t rootTris{ 0 }, rootClusters{ 0 }, touchingTris{ 0 }, touchingClusters{ 0 };
			for (size_t m = 0; m < mesh.meshlets.size(); ++m)
			{
				if (mesh.meshletCullInfo[m].parentError < 1.0e30f)
				{
					continue;
				}
				const StaticMeshMeshlet& meshlet{ mesh.meshlets[m] };
				const uint32_t triCount{ (meshlet.counts >> 8) & 0xFFu };
				const uint32_t vertexCount{ meshlet.counts & 0xFFu };
				bool touches{ false };
				for (uint32_t v = 0; v < vertexCount && !touches; ++v)
				{
					const uint32_t vertex{ mesh.meshletVertices[meshlet.vertexOffset + v] };
					touches = vertex < remap.size() && shared[remap[vertex]] != 0;
				}
				++rootClusters;
				rootTris += triCount;
				touchingClusters += touches ? 1u : 0u;
				touchingTris += touches ? triCount : 0u;
			}
			if (multi)
			{
				rootTrisMulti += rootTris;
				rootClustersMulti += rootClusters;
				rootTrisMultiTouching += touchingTris;
				rootClustersMultiTouching += touchingClusters;
				if (rootTris >= 2000)
				{
					std::printf("[submesh] %s submeshes %zu LOD0 %zu root clusters %llu tris %llu (touching border: %llu / %llu) shared positions %llu / %llu\n",
						GuidHexOf(entry.path()).c_str(), mesh.subMeshes.size(), mesh.indices.size() / 3, static_cast<uint64_t>(rootClusters),
						static_cast<uint64_t>(rootTris), static_cast<uint64_t>(touchingClusters), static_cast<uint64_t>(touchingTris),
						static_cast<uint64_t>(sharedHere), static_cast<uint64_t>(positions));
				}
			}
			else
			{
				rootTrisSingle += rootTris;
			}
		}
		std::printf("[submesh] plain meshes: single %llu (LOD0 %llu tris, root %llu tris) | multi %llu (LOD0 %llu tris, root clusters %llu tris %llu; "
			"roots touching a submesh border: clusters %llu tris %llu) | shared positions %llu / %llu\n",
			static_cast<uint64_t>(meshesSingle), static_cast<uint64_t>(lod0TrisSingle), static_cast<uint64_t>(rootTrisSingle),
			static_cast<uint64_t>(meshesMulti), static_cast<uint64_t>(lod0TrisMulti), static_cast<uint64_t>(rootClustersMulti),
			static_cast<uint64_t>(rootTrisMulti), static_cast<uint64_t>(rootClustersMultiTouching), static_cast<uint64_t>(rootTrisMultiTouching),
			static_cast<uint64_t>(sharedPositions), static_cast<uint64_t>(totalPositions));
	}

	// 計測(合否なし・opt-in): 重み付きグループ化(MeshletCookQuality.md §11)の A/B。cook 済み(非ページ化)の大きいメッシュを読み、同じ入力を
	// 重み 0(従来の重み)/ 10・共有の切り捨て 0 / 5 で cook し直して、クラスタ数・根・根の三角形・段数・「前の段の境界のうち内側に入った頂点」を出す。
	// 動かす: Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=MeshletCookedAssetAudit.DISABLED_WeightedGroupingOnLargestMeshes
	TEST(MeshletCookedAssetAudit, DISABLED_WeightedGroupingOnLargestMeshes)
	{
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		if (cookedDir.empty())
		{
			GTEST_SKIP() << "Cooked ディレクトリなし";
		}
		struct Entry final
		{
			std::filesystem::path path{};
			uint64_t lod0Triangles{ 0 };
		};
		std::vector<Entry> entries{};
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
			// 描画データを外したアセット(Server profile。頂点 / LOD が空)は対象外。
			if (!ReadMeshAssetFile(path.c_str(), loaded) || loaded.view.streaming.paged || loaded.view.indices.empty()
				|| loaded.view.meshletLods.empty())
			{
				continue;
			}
			entries.push_back(Entry{ entry.path(), loaded.view.indices.size() / 3 });
		}
		std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.lod0Triangles > b.lod0Triangles; });
		entries.resize(std::min<size_t>(entries.size(), 12));
		struct Variant final
		{
			const char* name;
			uint32_t weight;
			uint32_t minShared;
		};
		const Variant variants[]{ { "w0_s0", 0, 0 }, { "w10_s5", 10, 5 }, { "w10_s0", 10, 0 }, { "w100_s0", 100, 0 } };
		struct Sum final
		{
			uint64_t clusters{ 0 };
			uint64_t roots{ 0 };
			uint64_t rootTriangles{ 0 };
			MeshletBuildDiagnostics diagnostics{};
		};
		Sum sums[std::size(variants)]{};
		for (const Entry& e : entries)
		{
			RenderMeshData source{};
			const std::u8string path{ e.path.u8string() };
			ASSERT_TRUE(ReadMeshAssetFile(path.c_str(), source));
			std::printf("[wgroup] %s LOD0 triangles %llu submeshes %zu\n", GuidHexOf(e.path).c_str(),
				static_cast<uint64_t>(e.lod0Triangles), source.subMeshes.size());
			{
				// 重み無しの分割器が meshopt_partitionClusters と一致すること(実アセットの LOD0 クラスタで)。
				ASSERT_FALSE(source.meshletLods.empty());
				ASSERT_FALSE(source.vertices.empty());
				const StaticMeshMeshletLod& lod0{ source.meshletLods[0] };
				std::vector<uint32_t> clusterIndices{};
				std::vector<uint32_t> clusterIndexCounts{};
				for (uint32_t m = lod0.meshletOffset; m < lod0.meshletOffset + lod0.meshletCount; ++m)
				{
					const StaticMeshMeshlet& meshlet{ source.meshlets[m] };
					const uint32_t triangleCount{ (meshlet.counts >> 8) & 0xFFu };
					for (uint32_t t = 0; t < triangleCount; ++t)
					{
						const uint32_t packed{ source.meshletTriangles[meshlet.triangleOffset + t] };
						clusterIndices.push_back(source.meshletVertices[meshlet.vertexOffset + (packed & 0xFFu)]);
						clusterIndices.push_back(source.meshletVertices[meshlet.vertexOffset + ((packed >> 8) & 0xFFu)]);
						clusterIndices.push_back(source.meshletVertices[meshlet.vertexOffset + ((packed >> 16) & 0xFFu)]);
					}
					clusterIndexCounts.push_back(triangleCount * 3);
				}
				std::vector<uint32_t> expected(lod0.meshletCount);
				const size_t expectedCount{ meshopt_partitionClusters(expected.data(), clusterIndices.data(), clusterIndices.size(),
					clusterIndexCounts.data(), lod0.meshletCount, &source.vertices[0].position[0], source.vertices.size(), sizeof(StaticMeshVertex), 8) };
				std::vector<uint32_t> actual(lod0.meshletCount);
				const size_t actualCount{ PartitionClustersWeighted(actual.data(), ClusterPartitionInput{
					.clusterIndices = clusterIndices.data(), .totalIndexCount = clusterIndices.size(), .clusterIndexCounts = clusterIndexCounts.data(),
					.clusterCount = lod0.meshletCount, .vertexPositions = &source.vertices[0].position[0], .vertexCount = source.vertices.size(),
					.vertexPositionsStride = sizeof(StaticMeshVertex), .vertexWeights = nullptr, .minSharedVertices = 0, .targetPartitionSize = 8 }) };
				EXPECT_EQ(actualCount, expectedCount);
				EXPECT_EQ(actual, expected) << "重み無しの分割が meshopt_partitionClusters と違う";
			}
			for (size_t v = 0; v < std::size(variants); ++v)
			{
				RenderMeshData mesh{ source };
				MeshletBuildDiagnostics diagnostics{};
				MeshletBuildOptions options{};
				options.groupLockedBorderWeight = variants[v].weight;
				options.groupMinSharedVertices = variants[v].minShared;
				options.diagnostics = &diagnostics;
				BuildMeshlets(mesh, options);
				uint64_t roots{ 0 };
				uint64_t rootTriangles{ 0 };
				for (size_t m = 0; m < mesh.meshletCullInfo.size(); ++m)
				{
					if (mesh.meshletCullInfo[m].parentError > 1.0e30f)
					{
						++roots;
						rootTriangles += (mesh.meshlets[m].counts >> 8) & 0xFFu;
					}
				}
				const double released{ diagnostics.previousBorderVertices != 0
					? static_cast<double>(diagnostics.releasedBorderVertices) / static_cast<double>(diagnostics.previousBorderVertices) : 0.0 };
				std::printf("[wgroup]   %-8s clusters %zu roots %llu rootTris %llu levels %u border released %.1f%% (%llu / %llu)\n", variants[v].name,
					mesh.meshlets.size(), static_cast<uint64_t>(roots), static_cast<uint64_t>(rootTriangles), diagnostics.dagLevels,
					released * 100.0, static_cast<uint64_t>(diagnostics.releasedBorderVertices),
					static_cast<uint64_t>(diagnostics.previousBorderVertices));
				sums[v].clusters += mesh.meshlets.size();
				sums[v].roots += roots;
				sums[v].rootTriangles += rootTriangles;
				sums[v].diagnostics.previousBorderVertices += diagnostics.previousBorderVertices;
				sums[v].diagnostics.releasedBorderVertices += diagnostics.releasedBorderVertices;
			}
		}
		for (size_t v = 0; v < std::size(variants); ++v)
		{
			const double released{ sums[v].diagnostics.previousBorderVertices != 0
				? static_cast<double>(sums[v].diagnostics.releasedBorderVertices) / static_cast<double>(sums[v].diagnostics.previousBorderVertices) : 0.0 };
			std::printf("[wgroup] total %-8s clusters %llu roots %llu rootTris %llu border released %.1f%%\n", variants[v].name,
				static_cast<uint64_t>(sums[v].clusters), static_cast<uint64_t>(sums[v].roots),
				static_cast<uint64_t>(sums[v].rootTriangles), released * 100.0);
		}
	}

	TEST(MeshletCookedAssetAudit, DISABLED_DagDiagnosticsOfLargestMeshes)
	{
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		if (cookedDir.empty())
		{
			GTEST_SKIP() << "Sandbox の cooked ディレクトリが無い";
		}
		struct Entry final
		{
			std::filesystem::path path{};
			uint64_t lod0Triangles{ 0 };
			bool paged{ false };
		};
		std::vector<Entry> entries{};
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
			Entry e{ entry.path(), 0, loaded.view.streaming.paged };
			if (e.paged)
			{
				e.lod0Triangles = loaded.view.streaming.lod0TriangleCount;
			}
			else
			{
				e.lod0Triangles = loaded.view.indices.size() / 3;
			}
			entries.push_back(e);
		}
		std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.lod0Triangles > b.lod0Triangles; });
		uint32_t pagedShown{ 0 }, plainShown{ 0 };
		for (const Entry& e : entries)
		{
			if ((e.paged && pagedShown >= 6) || (!e.paged && plainShown >= 6))
			{
				continue;
			}
			(e.paged ? pagedShown : plainShown) += 1;
			const std::u8string path{ e.path.u8string() };
			LoadedRenderMesh loaded{};
			ASSERT_TRUE(ReadMeshAssetFile(path.c_str(), loaded));
			std::vector<ClusterDiag> clusters{};
			float boundsMin[3]{ loaded.view.boundsMin.GetX(), loaded.view.boundsMin.GetY(), loaded.view.boundsMin.GetZ() };
			float boundsMax[3]{ loaded.view.boundsMax.GetX(), loaded.view.boundsMax.GetY(), loaded.view.boundsMax.GetZ() };
			const auto push = [&](const StaticMeshMeshlet& header, const MeshletCullInfo& cull)
			{
				ClusterDiag d{};
				d.triangles = (header.counts >> 8) & 0xFFu;
				d.lodError = cull.lodError;
				d.lodRadius = cull.lodRadius;
				d.parentError = cull.parentError;
				d.parentRadius = cull.parentRadius;
				std::memcpy(d.lodCenter, cull.lodCenter, sizeof(d.lodCenter));
				std::memcpy(d.parentCenter, cull.parentCenter, sizeof(d.parentCenter));
				clusters.push_back(d);
			};
			if (e.paged)
			{
				const MeshStreamingView& sv{ loaded.view.streaming };
				const std::byte* const root{ sv.rootBlock.data() };
				for (uint32_t m = 0; m < sv.clusterCount; ++m)
				{
					StaticMeshMeshlet header{};
					MeshletCullInfo cull{};
					std::memcpy(&header, root + sv.root.meshletViewOffset + static_cast<uint64_t>(m) * sizeof(header), sizeof(header));
					std::memcpy(&cull, root + sv.root.cullInfoOffset + static_cast<uint64_t>(m) * sizeof(cull), sizeof(cull));
					push(header, cull);
				}
			}
			else
			{
				for (size_t m = 0; m < loaded.view.meshlets.size() && m < loaded.view.meshletCullInfo.size(); ++m)
				{
					push(loaded.view.meshlets[m], loaded.view.meshletCullInfo[m]);
				}
			}
			const std::string label{ std::string{ e.paged ? "paged " : "plain " } + GuidHexOf(e.path) };
			DumpDagDiagnostics(label.c_str(), clusters, boundsMin, boundsMax, static_cast<uint32_t>(e.lod0Triangles));
			if (!e.paged)
			{
				// 誤差の帯ごとに、その帯のクラスタの三角形から LOD0 の面までの実際の距離(標本上の最大)を測り、cook が持つ誤差と並べる。
				// 「cook の誤差 ≫ 実際のずれ」なら誤差の過大評価、同程度なら簡約そのものが粗くできていない。
				RenderMeshData mesh{};
				ASSERT_TRUE(ReadMeshAssetFile(path.c_str(), mesh));
				std::array<std::vector<uint32_t>, 24> bandIndices{};
				std::array<float, 24> bandMaxError{};
				for (size_t m = 0; m < mesh.meshlets.size() && m < mesh.meshletCullInfo.size(); ++m)
				{
					const float error{ mesh.meshletCullInfo[m].lodError };
					uint32_t band{ 0 };
					if (error > 0.0f)
					{
						band = static_cast<uint32_t>(std::clamp(static_cast<int32_t>(std::floor(std::log2(error))) + 13, 1, 23));
					}
					bandMaxError[band] = (std::max)(bandMaxError[band], error);
					const StaticMeshMeshlet& meshlet{ mesh.meshlets[m] };
					const uint32_t triCount{ (meshlet.counts >> 8) & 0xFFu };
					for (uint32_t t = 0; t < triCount; ++t)
					{
						const uint32_t packed{ mesh.meshletTriangles[meshlet.triangleOffset + t] };
						for (uint32_t k = 0; k < 3; ++k)
						{
							bandIndices[band].push_back(mesh.meshletVertices[meshlet.vertexOffset + ((packed >> (8 * k)) & 0xFFu)]);
						}
					}
				}
				std::printf("[dagdiag]   band: cook error max -> actual max distance to LOD0 (ratio):");
				for (uint32_t b = 1; b < 24; ++b)
				{
					if (bandIndices[b].empty())
					{
						continue;
					}
					const float actual{ MaxSampleDistanceToSurface(mesh, bandIndices[b], mesh.indices) };
					std::printf(" [%.4gm] %.4g->%.4g (%.1fx)", std::exp2(static_cast<float>(static_cast<int32_t>(b) - 13)), bandMaxError[b], actual,
						actual > 0.0f ? bandMaxError[b] / actual : 0.0f);
				}
				std::printf("\n");
			}
		}
	}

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
				// クラスタの表は根ブロックにある(全クラスタのヘッダ 32 B と cullInfo 48 B。MeshStreaming.md §4.5)。lods の先頭行は
				// 互換用に全クラスタを指すので LOD0 の範囲には使えない。LOD0 の三角形数は view の統計値、LOD0 のクラスタ数は
				// 「自分の誤差が 0」のクラスタ数で近似する(簡約で形が変わらなかった粗い段も含みうる)。
				++pagedMeshes;
				pagedHierarchyBytes += treeBytes;
				const MeshStreamingView& sv{ loaded.view.streaming };
				pagedRootBytes += sv.rootBlock.size();
				clusters += sv.clusterCount;
				const std::byte* const root{ sv.rootBlock.data() };
				const uint64_t headersEnd{ static_cast<uint64_t>(sv.root.meshletViewOffset) + static_cast<uint64_t>(sv.clusterCount) * sizeof(StaticMeshMeshlet) };
				const uint64_t cullEnd{ static_cast<uint64_t>(sv.root.cullInfoOffset) + static_cast<uint64_t>(sv.clusterCount) * sizeof(MeshletCullInfo) };
				ASSERT_LE(headersEnd, sv.rootBlock.size());
				ASSERT_LE(cullEnd, sv.rootBlock.size());
				lod0Triangles += sv.lod0TriangleCount;
				for (uint32_t m = 0; m < sv.clusterCount; ++m)
				{
					StaticMeshMeshlet clusterHeader{};
					MeshletCullInfo cullInfo{};
					std::memcpy(&clusterHeader, root + sv.root.meshletViewOffset + static_cast<uint64_t>(m) * sizeof(clusterHeader), sizeof(clusterHeader));
					std::memcpy(&cullInfo, root + sv.root.cullInfoOffset + static_cast<uint64_t>(m) * sizeof(cullInfo), sizeof(cullInfo));
					const uint64_t triCount{ (clusterHeader.counts >> 8) & 0xFFu };
					triangles += triCount;
					tinyClusters += triCount < 16 ? 1u : 0u;
					lod0Clusters += cullInfo.lodError == 0.0f ? 1u : 0u;
					if (cullInfo.parentError > 1.0e30f)
					{
						++rootClusters;
						rootTriangles += triCount;
					}
				}
				continue;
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

	// 段ごとの診断(MeshletCookQuality.md §12)の計測(合否なし・opt-in): cook 済み(非ページ化・描画データあり)のメッシュを同じ入力から
	// 従来(Greedy)/ 空間分割(Spatial。§10 の sp2 = 最小 112・fill 1.0)で cook し直し、段ごとの表を印字する。
	// Spatial のクラスタ増(§10 の +12%)が端数 / 頂点律速 / 接続性(持ち越し・単独)のどれに帰属するかを見る。
	// ページ化メッシュは cook 済みに LOD0 の index が無いので cook し直せない(対象外。上位の大きいメッシュの一部が抜ける)。
	// 動かす: Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=MeshletCookedAssetAudit.DISABLED_DagLevelStatistics*
	namespace
	{
		struct DagLevelEntry final
		{
			std::filesystem::path path{};
			uint64_t lod0Triangles{ 0 };
		};

		// 非ページ化・描画データありの cook 済みメッシュを LOD0 の三角形数の降順で集める。対象外(古い schema 版・ページ化・描画データなし =
		// Server profile)は数えて印字し、現行の schema 版なのに読めないものは黙って外さず失敗にする(壊れた cooked を計測から落とさない)。
		[[nodiscard]] std::vector<DagLevelEntry> CollectPlainMeshEntries(const std::filesystem::path& cookedDir)
		{
			std::vector<DagLevelEntry> entries{};
			uint64_t staleMeshes{ 0 }, pagedMeshes{ 0 }, withoutRenderData{ 0 };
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
					++staleMeshes;
					continue;
				}
				LoadedRenderMesh loaded{};
				if (!ReadMeshAssetFile(path.c_str(), loaded))
				{
					ADD_FAILURE() << "現行の schema 版の StaticMesh が読めない: " << reinterpret_cast<const char*>(path.c_str());
					continue;
				}
				if (loaded.view.streaming.paged)
				{
					++pagedMeshes;
					continue;
				}
				if (loaded.view.indices.empty() || loaded.view.meshletLods.empty())
				{
					++withoutRenderData;
					continue;
				}
				entries.push_back(DagLevelEntry{ entry.path(), loaded.view.indices.size() / 3 });
			}
			std::sort(entries.begin(), entries.end(), [](const DagLevelEntry& a, const DagLevelEntry& b) { return a.lod0Triangles > b.lod0Triangles; });
			std::printf("[daglevel] plain meshes %zu (excluded: paged %llu, without render data %llu, stale schema %llu)\n", entries.size(),
				pagedMeshes, withoutRenderData, staleMeshes);
			return entries;
		}

		struct DagLevelCookResult final
		{
			MeshletBuildDiagnostics diagnostics{};
			uint64_t meshes{ 0 };
			uint64_t clusters{ 0 };
			uint64_t lod0Clusters{ 0 };
			uint64_t roots{ 0 };
			uint64_t triangles{ 0 };
			uint64_t rootTriangles{ 0 };
		};

		[[nodiscard]] DagLevelCookResult CookWithDagLevelDiagnostics(const RenderMeshData& source, const MeshletClusterPartitioning partitioning)
		{
			RenderMeshData mesh{ source };
			DagLevelCookResult r{};
			MeshletBuildOptions options{};
			options.clusterPartitioning = partitioning;
			options.diagnostics = &r.diagnostics;
			BuildMeshlets(mesh, options);
			r.meshes = 1;
			r.clusters = mesh.meshlets.size();
			r.lod0Clusters = mesh.meshletLods.empty() ? 0u : mesh.meshletLods.front().meshletCount;
			for (size_t m = 0; m < mesh.meshlets.size(); ++m)
			{
				const uint64_t triCount{ (mesh.meshlets[m].counts >> 8) & 0xFFu };
				r.triangles += triCount;
				if (m < mesh.meshletCullInfo.size() && mesh.meshletCullInfo[m].parentError > 1.0e30f)
				{
					++r.roots;
					r.rootTriangles += triCount;
				}
			}
			return r;
		}

		void AccumulateDagLevelResult(DagLevelCookResult& into, const DagLevelCookResult& from)
		{
			AccumulateMeshletBuildDiagnostics(into.diagnostics, from.diagnostics);
			into.meshes += from.meshes;
			into.clusters += from.clusters;
			into.lod0Clusters += from.lod0Clusters;
			into.roots += from.roots;
			into.triangles += from.triangles;
			into.rootTriangles += from.rootTriangles;
		}

		[[nodiscard]] const char* PartitioningName(const MeshletClusterPartitioning partitioning)
		{
			return partitioning == MeshletClusterPartitioning::Spatial ? "spatial" : "greedy";
		}

		// 段ごとの表(読み方は MeshletCookQuality.md §12)。
		void PrintDagLevelTable(const char* label, const DagLevelCookResult& r)
		{
			using Level = MeshletBuildLevelDiagnostics;
			// %llu の引数は uint64_t のまま渡す(この環境では unsigned long long。ファイル内の他の印字と同じ)。
			std::printf("[daglevel] %s: meshes %llu clusters %llu (LOD0 %llu, root %llu) triangles %llu (root %llu) levels %u\n", label, r.meshes,
				r.clusters, r.lod0Clusters, r.roots, r.triangles, r.rootTriangles, r.diagnostics.dagLevels);
			std::printf("[daglevel]   L |  in-cl  groups  prog  carry(small/stall/empty) parented carried single"
				" | tris: in -> target -> simp -> prune -> final (carried) [pruned/sloppy grp]"
				" | positions lock: submesh%% / border%% | seam%%"
				" | stepErr: simp/sloppy/edge/prune/disc/other avg max (groupMax)"
				" | emitted: clusters (tri-bound/vert-bound/partial) tris tri/cl vert/cl\n");
			for (size_t L = 0; L < r.diagnostics.levels.size(); ++L)
			{
				const Level& a{ r.diagnostics.levels[L] };
				const double positions{ a.uniquePositions > 0 ? 100.0 / static_cast<double>(a.uniquePositions) : 0.0 };
				const double clusters{ a.clusters > 0 ? 1.0 / static_cast<double>(a.clusters) : 0.0 };
				std::printf("[daglevel]  %2zu | %6llu %7llu %5llu %6llu/%5llu/%4llu %8llu %7llu %6llu"
					" | %9llu -> %9llu -> %9llu -> %9llu -> %9llu (%8llu) [%5llu/%5llu]"
					" | %9llu %5.1f%% / %5.1f%% | %5.1f%%"
					" | %5llu/%5llu/%5llu/%5llu/%5llu/%5llu %.3g %.3g (%.3g)"
					" | %7llu (%6llu/%6llu/%6llu) %9llu %5.1f %5.1f\n",
					L, a.inputClusters, a.groups, a.groupsProgressed, a.groupsCarriedTooSmall, a.groupsCarriedNoProgress,
					a.groupsCarriedEmptyEmit, a.clustersParented, a.clustersCarried, a.clustersUngroupable,
					a.inputTriangles, a.targetTriangles, a.simplifiedTriangles, a.prunedTriangles, a.finalTriangles, a.carriedTriangles,
					a.groupsPruned, a.groupsSloppyAdopted,
					a.uniquePositions, static_cast<double>(a.lockedSubmeshBorder) * positions, static_cast<double>(a.lockedGroupBorder) * positions,
					static_cast<double>(a.seamPositions) * positions,
					a.stepErrorFromSimplify, a.stepErrorFromSloppy, a.stepErrorEdgeCapped, a.stepErrorFromPrune, a.stepErrorFromDiscontinuity, a.stepErrorOther,
					a.groupsProgressed > 0 ? a.stepErrorSum / static_cast<double>(a.groupsProgressed) : 0.0, static_cast<double>(a.stepErrorMax),
					static_cast<double>(a.groupErrorMax),
					a.clusters, a.clustersTriangleBound, a.clustersVertexBound, a.clustersPartial, a.emittedTriangles,
					static_cast<double>(a.emittedTriangles) * clusters, static_cast<double>(a.emittedVertices) * clusters);
			}
			// ヒストグラム(16 刻み。最後の箱は 112..128)。
			for (size_t L = 0; L < r.diagnostics.levels.size(); ++L)
			{
				const Level& a{ r.diagnostics.levels[L] };
				if (a.clusters == 0)
				{
					continue;
				}
				std::printf("[daglevel]  %2zu hist tri:", L);
				for (uint32_t b = 0; b < Level::kHistogramBins; ++b)
				{
					std::printf(" %llu", a.triangleHistogram[b]);
				}
				std::printf(" | vert:");
				for (uint32_t b = 0; b < Level::kHistogramBins; ++b)
				{
					std::printf(" %llu", a.vertexHistogram[b]);
				}
				std::printf("\n");
			}
			// LOD 球の肥大(親を作れたグループ。VeniceGpuGapPlan.md §4 P0(1))。箱 = <1 / 1-1.25 / 1.25-1.5 / 1.5-2 / 2-3 / 3-5 / 5+。
			// r/child = グループ球 ÷ 子の LOD 球の最大半径(この段のグループ化で膨らんだ分)、r/extent = グループ球 ÷ 入力三角形の AABB の対角の半分。
			for (size_t L = 0; L < r.diagnostics.levels.size(); ++L)
			{
				const Level& a{ r.diagnostics.levels[L] };
				if (a.groupsProgressed == 0)
				{
					continue;
				}
				// 平均は有限の比の件数で割る(退化 = 有限でない比は箱 5+ に入り、件数を別に出す。0 件なら印字しない)。
				const auto average = [&](const double sum, const uint64_t degenerate)
				{
					const uint64_t finite{ a.groupsProgressed - std::min(degenerate, a.groupsProgressed) };
					return finite > 0 ? sum / static_cast<double>(finite) : 0.0;
				};
				std::printf("[daglevel]  %2zu lod-sphere r/child:", L);
				for (uint32_t b = 0; b < Level::kLodSphereRatioBins; ++b)
				{
					std::printf(" %llu", a.lodSphereToChildHistogram[b]);
				}
				std::printf(" avg %.3g", average(a.lodSphereToChildSum, a.lodSphereToChildDegenerate));
				if (a.lodSphereToChildDegenerate > 0)
				{
					std::printf(" (non-finite %llu)", a.lodSphereToChildDegenerate);
				}
				std::printf(" | r/extent:");
				for (uint32_t b = 0; b < Level::kLodSphereRatioBins; ++b)
				{
					std::printf(" %llu", a.lodSphereToExtentHistogram[b]);
				}
				std::printf(" avg %.3g", average(a.lodSphereToExtentSum, a.lodSphereToExtentDegenerate));
				if (a.lodSphereToExtentDegenerate > 0)
				{
					std::printf(" (non-finite %llu)", a.lodSphereToExtentDegenerate);
				}
				std::printf(" (bins <1");
				for (uint32_t b = 1; b < Level::kLodSphereRatioBins; ++b)
				{
					std::printf(" %g", static_cast<double>(Level::kLodSphereRatioLowerEdges[b]));
				}
				std::printf("+)\n");
			}
		}

		constexpr MeshletClusterPartitioning kDagLevelVariants[]{ MeshletClusterPartitioning::Greedy, MeshletClusterPartitioning::Spatial };
	}

	TEST(MeshletCookedAssetAudit, DISABLED_DagLevelStatisticsOfLargestMeshes)
	{
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		if (cookedDir.empty())
		{
			GTEST_SKIP() << "Cooked ディレクトリなし";
		}
		std::vector<DagLevelEntry> entries{ CollectPlainMeshEntries(cookedDir) };
		if (entries.empty())
		{
			GTEST_SKIP() << "対象(非ページ化・描画データあり・現行の schema 版)の StaticMesh が 0 件";
		}
		entries.resize(std::min<size_t>(entries.size(), 12));
		DagLevelCookResult totals[std::size(kDagLevelVariants)]{};
		for (const DagLevelEntry& e : entries)
		{
			RenderMeshData source{};
			const std::u8string path{ e.path.u8string() };
			ASSERT_TRUE(ReadMeshAssetFile(path.c_str(), source));
			for (size_t v = 0; v < std::size(kDagLevelVariants); ++v)
			{
				const DagLevelCookResult r{ CookWithDagLevelDiagnostics(source, kDagLevelVariants[v]) };
				// attrs = 追加の頂点属性(kMeshVertexAttribute*。cook し直しは元と同じ属性で行う = 継ぎ目 Protect が元の cook と一致する)。
				const std::string label{ GuidHexOf(e.path) + " LOD0 " + std::to_string(e.lod0Triangles) + " tris submeshes "
					+ std::to_string(source.subMeshes.size()) + " attrs " + std::to_string(source.vertexAttributeFlags) + " "
					+ PartitioningName(kDagLevelVariants[v]) };
				PrintDagLevelTable(label.c_str(), r);
				AccumulateDagLevelResult(totals[v], r);
			}
		}
		for (size_t v = 0; v < std::size(kDagLevelVariants); ++v)
		{
			const std::string label{ std::string{ "total of largest " } + std::to_string(entries.size()) + " " + PartitioningName(kDagLevelVariants[v]) };
			PrintDagLevelTable(label.c_str(), totals[v]);
		}
	}

	TEST(MeshletCookedAssetAudit, DISABLED_DagLevelStatisticsOfAllMeshes)
	{
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		if (cookedDir.empty())
		{
			GTEST_SKIP() << "Cooked ディレクトリなし";
		}
		const std::vector<DagLevelEntry> entries{ CollectPlainMeshEntries(cookedDir) };
		if (entries.empty())
		{
			GTEST_SKIP() << "対象(非ページ化・描画データあり・現行の schema 版)の StaticMesh が 0 件";
		}
		DagLevelCookResult totals[std::size(kDagLevelVariants)]{};
		uint64_t meshesWithAttributes{ 0 };
		for (const DagLevelEntry& e : entries)
		{
			RenderMeshData source{};
			const std::u8string path{ e.path.u8string() };
			ASSERT_TRUE(ReadMeshAssetFile(path.c_str(), source));
			meshesWithAttributes += source.vertexAttributeFlags != 0 ? 1u : 0u;
			for (size_t v = 0; v < std::size(kDagLevelVariants); ++v)
			{
				AccumulateDagLevelResult(totals[v], CookWithDagLevelDiagnostics(source, kDagLevelVariants[v]));
			}
		}
		std::printf("[daglevel] meshes with extra vertex attributes (color0 / uv1): %llu / %zu\n", meshesWithAttributes, entries.size());
		for (size_t v = 0; v < std::size(kDagLevelVariants); ++v)
		{
			const std::string label{ std::string{ "total of all plain meshes " } + PartitioningName(kDagLevelVariants[v]) };
			PrintDagLevelTable(label.c_str(), totals[v]);
		}
	}
}
