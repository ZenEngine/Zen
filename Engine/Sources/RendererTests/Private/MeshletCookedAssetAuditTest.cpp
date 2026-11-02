#include "TestPaths.h" // FindSandboxCookedDir(exe 相対)
#include <ZnMeshCook/ClusterPartition.h>
#include "MeshletBoundsTestUtil.h"
#include <ZnMeshCook/RenderMesh.h>
#include <ZnMeshCook/ImportedMeshGeometry.h>
#include <ZnMeshCook/MeshCook.products.generated.h> // ProductTraits<MeshProduct>::kVersion(stale の判定)
#include <ZnAsset/AssetFile.h>
#include <ZnCore/Misc/ThirdPartyWarnings.h>
ZEN_THIRD_PARTY_INCLUDES_START
#include <meshoptimizer.h>
ZEN_THIRD_PARTY_INCLUDES_END
#include <cfloat>
#include <cinttypes>
#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <array>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <ZnMeshCook/MeshVertexPack.h> // kPackedMeshVertexStride(§51.12 の byte の内訳)
#include <set>
#include <string>
#include <cmath>
#include <optional>
#include <vector>
#include <system_error>
#include <tuple>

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

			// 材質(単一材質の slot・多材質クラスタの範囲表)= 読み手と同じ検査(MeshletMultiMaterialClusters.md F4)。旧 cooked の互換の前提 =
			// 全 slot < 0xFF00(F1)。
			EXPECT_LE(maxSlot, kMeshletMaxMaterialSlot) << name << ": materialSlot が多材質の印と衝突する";
			{
				std::string tableError{};
				EXPECT_TRUE(ValidateMeshletMaterialTables(Span<const StaticMeshMeshlet>{ mesh.meshlets.data(), mesh.meshlets.size() },
					Span<const uint32_t>{ mesh.meshletTriangles.data(), mesh.meshletTriangles.size() }, 0, maxSlot, &tableError))
					<< name << ": " << tableError;
			}
			for (size_t m = 0; m < mesh.meshlets.size(); ++m)
			{
				const StaticMeshMeshlet& meshlet{ mesh.meshlets[m] };
				const uint32_t vertexCount{ meshlet.counts & 0xFF };
				const uint32_t triCount{ (meshlet.counts >> 8) & 0xFF };
				ASSERT_GT(triCount, 0u) << name << " meshlet " << m;
				ASSERT_LE(vertexCount, kMeshletMaxVertices) << name << " meshlet " << m;
				ASSERT_LE(triCount, kMeshletMaxTriangles) << name << " meshlet " << m;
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

		// 過去の監査との比較用の距離だけの旧式。視線方向・画面端の投影倍率を扱う現在の ProjectClusterErrorPx とは異なる。
		// この値で選んだ切り口を、出荷シェーダの LOD 選択や GPU の描画三角形数との一致検証には使わない。
		[[nodiscard]] float LegacyDistanceErrorPx(const float* cameraPos, const float lodScale, const float* center, const float radius, const float error)
		{
			const float dx{ center[0] - cameraPos[0] };
			const float dy{ center[1] - cameraPos[1] };
			const float dz{ center[2] - cameraPos[2] };
			const float distance{ (std::max)(std::sqrt(dx * dx + dy * dy + dz * dz) - radius, 1.0e-3f) };
			return error * lodScale / distance;
		}

		// 1 メッシュの DAG の診断: 誤差の帯(log2)ごとのクラスタ数・三角形数と、カメラをメッシュの境界の中心から距離 D に置いたときに
		// 旧 distance-only の切り口(自分 ≤ T < 親)が選ぶクラスタ・三角形数、その内訳。現在の GPU の切り口とは比較しない。
		void DumpLegacyDistanceDagDiagnostics(const char* label, const std::vector<ClusterDiag>& clusters, const float* boundsMin, const float* boundsMax,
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
			std::printf("[dagdiag-distance-only] legacy projection; cut counts are not comparable with current production GPU LOD\n");
			std::printf("[dagdiag-distance-only] %s bounds %.2f x %.2f x %.2f m | clusters %zu (LOD0 %llu, root %llu) triangles %llu (LOD0 %u, root %llu)\n",
				label, size[0], size[1], size[2], clusters.size(), static_cast<uint64_t>(lod0Clusters),
				static_cast<uint64_t>(rootClusters), static_cast<uint64_t>(totalTriangles), lod0Triangles,
				static_cast<uint64_t>(rootTriangles));
			std::printf("[dagdiag-distance-only]   error bands (clusters/triangles):");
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
					const float selfPx{ LegacyDistanceErrorPx(cameraPos, kLodScale, c.lodCenter, c.lodRadius, c.lodError) };
					const float parentPx{ root ? 0.0f : LegacyDistanceErrorPx(cameraPos, kLodScale, c.parentCenter, c.parentRadius, c.parentError) };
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
				std::printf("[dagdiag-distance-only]   D=%4.0fm: chosen %llu clusters / %llu tris (root %llu / %llu) | parent px avg %.2f, r/d avg %.2f, camera inside parent sphere %llu\n",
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
			DumpLegacyDistanceDagDiagnostics(label.c_str(), clusters, boundsMin, boundsMax, static_cast<uint32_t>(e.lod0Triangles));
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
		uint64_t vertices{ 0 }; // 頂点バッファの頂点数(頂点を動かす簡約 = MeshletCookQuality.md §16 が足した頂点を含む)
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
				vertices += sv.lod0VertexCount; // 書き出し時の mesh.vertices の数(足した頂点を含む)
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
			vertices += mesh.vertices.size();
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
			"triangles=%llu (LOD0 %llu, root %llu) vertices=%llu hierarchyBytes=%llu (paged %llu) pagedRootBytes=%llu\n",
			static_cast<unsigned long long>(meshes), static_cast<unsigned long long>(pagedMeshes), static_cast<unsigned long long>(meshesWithHierarchy),
			static_cast<unsigned long long>(clusters), static_cast<unsigned long long>(lod0Clusters), static_cast<unsigned long long>(rootClusters),
			static_cast<unsigned long long>(tinyClusters), static_cast<unsigned long long>(triangles), static_cast<unsigned long long>(lod0Triangles),
			static_cast<unsigned long long>(rootTriangles), static_cast<unsigned long long>(vertices), static_cast<unsigned long long>(hierarchyBytes),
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
			std::printf("[daglevel] %s: meshes %llu clusters %llu (LOD0 %llu, root %llu) triangles %llu (root %llu) levels %u"
				" vertex-update kept %llu\n", label, r.meshes,
				r.clusters, r.lod0Clusters, r.roots, r.triangles, r.rootTriangles, r.diagnostics.dagLevels, r.diagnostics.vertexUpdateKeptVertices);
			std::printf("[daglevel]   L |  in-cl  groups  prog  carry(small/stall/empty) parented carried single"
				" | tris: in -> target -> simp -> prune -> final (carried) [pruned/sloppy/update grp] +verts"
				" | positions lock: submesh%% / border%% | seam%%"
				" | stepErr: simp/sloppy/edge/prune/disc/other avg max (groupMax)"
				" | emitted: clusters (tri-bound/vert-bound/partial) tris tri/cl vert/cl\n");
			for (size_t L = 0; L < r.diagnostics.levels.size(); ++L)
			{
				const Level& a{ r.diagnostics.levels[L] };
				const double positions{ a.uniquePositions > 0 ? 100.0 / static_cast<double>(a.uniquePositions) : 0.0 };
				const double clusters{ a.clusters > 0 ? 1.0 / static_cast<double>(a.clusters) : 0.0 };
				std::printf("[daglevel]  %2zu | %6llu %7llu %5llu %6llu/%5llu/%4llu %8llu %7llu %6llu"
					" | %9llu -> %9llu -> %9llu -> %9llu -> %9llu (%8llu) [%5llu/%5llu/%5llu] %8llu"
					" | %9llu %5.1f%% / %5.1f%% | %5.1f%%"
					" | %5llu/%5llu/%5llu/%5llu/%5llu/%5llu %.3g %.3g (%.3g)"
					" | %7llu (%6llu/%6llu/%6llu) %9llu %5.1f %5.1f\n",
					L, a.inputClusters, a.groups, a.groupsProgressed, a.groupsCarriedTooSmall, a.groupsCarriedNoProgress,
					a.groupsCarriedEmptyEmit, a.clustersParented, a.clustersCarried, a.clustersUngroupable,
					a.inputTriangles, a.targetTriangles, a.simplifiedTriangles, a.prunedTriangles, a.finalTriangles, a.carriedTriangles,
					a.groupsPruned, a.groupsSloppyAdopted, a.groupsVertexUpdated, a.vertexUpdateAppendedVertices,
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

	// クラスタ分割の掃引(MeshletCookQuality.md §14。合否なし・opt-in): 非ページ化の全メッシュを cook の既定(MeshCookHostApi.cpp の
	// kCookMeshletOptions = V3: 不連続線の下限 Off・属性の重みに辺長の係数なし)+ 分割の変種で cook し直し、クラスタ数・端数・下限との差を
	// 段ごとと入力の大きさごとに印字する。変種ごとに別のテスト(並列のプロセスで回せる)。
	// 動かす: Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=*MeshletClusterSweep*<変種名>*
	namespace
	{
		struct ClusterSweepVariant final
		{
			const char* name;
			MeshletClusterPartitioning partitioning; // 親の段(と、lod0 が Default なら LOD0)
			MeshletClusterPartitioning lod0;
			uint32_t spatialMinTriangles;
			float spatialFillWeight;
			float fillAwareFillWeight{ 1.0f };
			float fillAwareConnectivityWeight{ 0.0f };
			uint32_t fillAwareGreedyLeafClusters{ 0 };
		};

		constexpr MeshletClusterPartitioning kSweepGreedy{ MeshletClusterPartitioning::Greedy };
		constexpr MeshletClusterPartitioning kSweepSpatial{ MeshletClusterPartitioning::Spatial };
		constexpr MeshletClusterPartitioning kSweepSame{ MeshletClusterPartitioning::Default };
		constexpr MeshletClusterPartitioning kSweepFill{ MeshletClusterPartitioning::FillAware };

		const ClusterSweepVariant kClusterSweepVariants[]{
			{ "greedy", kSweepGreedy, kSweepSame, 0, -1.0f },
			{ "sp112_f100", kSweepSpatial, kSweepSame, 112, 1.0f },
			{ "sp112_f075", kSweepSpatial, kSweepSame, 112, 0.75f },
			{ "sp112_f050", kSweepSpatial, kSweepSame, 112, 0.5f },
			{ "sp112_f025", kSweepSpatial, kSweepSame, 112, 0.25f },
			{ "sp96_f050", kSweepSpatial, kSweepSame, 96, 0.5f },
			{ "sp64_f050", kSweepSpatial, kSweepSame, 64, 0.5f },
			{ "sp120_f050", kSweepSpatial, kSweepSame, 120, 0.5f },
			{ "sp64_f100", kSweepSpatial, kSweepSame, 64, 1.0f },
			{ "lod0sp112_f100", kSweepGreedy, kSweepSpatial, 112, 1.0f },
			{ "parentsp112_f100", kSweepSpatial, kSweepGreedy, 112, 1.0f },
			{ "fa_w000_c000", kSweepFill, kSweepSame, 0, -1.0f, 0.0f, 0.0f },
			{ "fa_w025_c000", kSweepFill, kSweepSame, 0, -1.0f, 0.25f, 0.0f },
			{ "fa_w100_c000", kSweepFill, kSweepSame, 0, -1.0f, 1.0f, 0.0f },
			{ "fa_w400_c000", kSweepFill, kSweepSame, 0, -1.0f, 4.0f, 0.0f },
			{ "fa_w100_c025", kSweepFill, kSweepSame, 0, -1.0f, 1.0f, 0.25f },
			{ "fa_w100_c100", kSweepFill, kSweepSame, 0, -1.0f, 1.0f, 1.0f },
			{ "fa_w400_c100", kSweepFill, kSweepSame, 0, -1.0f, 4.0f, 1.0f },
			{ "fa_w100_k2", kSweepFill, kSweepSame, 0, -1.0f, 1.0f, 0.0f, 2 },
			{ "fa_w100_k4", kSweepFill, kSweepSame, 0, -1.0f, 1.0f, 0.0f, 4 },
			{ "fa_w100_k8", kSweepFill, kSweepSame, 0, -1.0f, 1.0f, 0.0f, 8 },
			{ "fa_w100_k16", kSweepFill, kSweepSame, 0, -1.0f, 1.0f, 0.0f, 16 },
		};

		class MeshletClusterSweep : public testing::TestWithParam<ClusterSweepVariant>
		{
		};

		void PrintClusterSweep(const ClusterSweepVariant& variant, const DagLevelCookResult& r)
		{
			using Level = MeshletBuildLevelDiagnostics;
			uint64_t partial{ 0 }, lowerBound{ 0 };
			for (const Level& a : r.diagnostics.levels)
			{
				partial += a.clustersPartial;
				for (uint32_t b = 0; b < Level::kEmitCallSizeBins; ++b)
				{
					lowerBound += a.clustersLowerBoundBySize[b];
				}
			}
			const Level empty{};
			const Level& l0{ r.diagnostics.levels.empty() ? empty : r.diagnostics.levels.front() };
			const auto percent = [](const uint64_t a, const uint64_t b) { return b > 0 ? 100.0 * static_cast<double>(a) / static_cast<double>(b) : 0.0; };
			std::printf("[sweep] %s: meshes %llu clusters %llu (LOD0 %llu, parents %llu, root %llu) triangles %llu (root %llu) partial %.1f%% (LOD0 %.1f%%)"
				" lowerBound %llu (excess %+.1f%%) levels %u\n",
				variant.name, r.meshes, r.clusters, r.lod0Clusters, r.clusters - r.lod0Clusters, r.roots, r.triangles, r.rootTriangles,
				percent(partial, r.clusters), percent(l0.clustersPartial, l0.clusters), lowerBound,
				percent(r.clusters, lowerBound) - 100.0, r.diagnostics.dagLevels);
			// 段ごと: 発行 / 端数 / 下限 / 平均の三角形と頂点。
			for (size_t L = 0; L < r.diagnostics.levels.size(); ++L)
			{
				const Level& a{ r.diagnostics.levels[L] };
				uint64_t lb{ 0 }, calls{ 0 };
				for (uint32_t b = 0; b < Level::kEmitCallSizeBins; ++b)
				{
					lb += a.clustersLowerBoundBySize[b];
					calls += a.emitCallsBySize[b];
				}
				std::printf("[sweep] %s L%zu calls %llu clusters %llu lowerBound %llu (excess %+.1f%%) partial %llu (%.1f%%) tri/cl %.1f vert/cl %.1f\n",
					variant.name, L, calls, a.clusters, lb, percent(a.clusters, lb) - 100.0, a.clustersPartial, percent(a.clustersPartial, a.clusters),
					a.clusters > 0 ? static_cast<double>(a.emittedTriangles) / static_cast<double>(a.clusters) : 0.0,
					a.clusters > 0 ? static_cast<double>(a.emittedVertices) / static_cast<double>(a.clusters) : 0.0);
			}
			// 未充填の三角形スロット(Σ (128 − 三角形))の出どころとカリング球の半径の和(LOD0 / 親の段の和)。
			for (uint32_t part = 0; part < 2; ++part)
			{
				Level sum{};
				uint64_t clusters{ 0 };
				for (size_t L = (part == 0 ? 0 : 1); L < (part == 0 ? std::min<size_t>(1, r.diagnostics.levels.size()) : r.diagnostics.levels.size()); ++L)
				{
					const Level& a{ r.diagnostics.levels[L] };
					sum.unfilledSlots += a.unfilledSlots;
					sum.unfilledSmallInput += a.unfilledSmallInput;
					sum.unfilledSmallInputSameMaterial += a.unfilledSmallInputSameMaterial;
					sum.unfilledVertexBound += a.unfilledVertexBound;
					sum.unfilledSmallParts += a.unfilledSmallParts;
					sum.unfilledRounding += a.unfilledRounding;
					sum.unfilledCut += a.unfilledCut;
					sum.clusterRadiusSum += a.clusterRadiusSum;
					clusters += a.clusters;
				}
				std::printf("[sweep] %s %s unfilled %llu (%.1f%% of slots) smallInput %llu (%.1f%%; same material %llu = %.1f%%) vertexBound %llu (%.1f%%)"
					" smallParts %llu (%.1f%%) rounding %llu (%.1f%%) cut %llu (%.1f%%) | radiusSum %.6g\n", variant.name, part == 0 ? "LOD0" : "parents",
					sum.unfilledSlots, percent(sum.unfilledSlots, clusters * kMeshletMaxTriangles),
					sum.unfilledSmallInput, percent(sum.unfilledSmallInput, sum.unfilledSlots),
					sum.unfilledSmallInputSameMaterial, percent(sum.unfilledSmallInputSameMaterial, sum.unfilledSlots),
					sum.unfilledVertexBound, percent(sum.unfilledVertexBound, sum.unfilledSlots),
					sum.unfilledSmallParts, percent(sum.unfilledSmallParts, sum.unfilledSlots),
					sum.unfilledRounding, percent(sum.unfilledRounding, sum.unfilledSlots),
					sum.unfilledCut, percent(sum.unfilledCut, sum.unfilledSlots), sum.clusterRadiusSum);
			}
			// 入力の大きさごと(LOD0 = サブメッシュの大きさ / 親の段の和 = グループの簡約結果の大きさ)。
			for (uint32_t part = 0; part < 2; ++part)
			{
				for (uint32_t b = 0; b < Level::kEmitCallSizeBins; ++b)
				{
					uint64_t calls{ 0 }, clusters{ 0 }, lb{ 0 }, partialClusters{ 0 };
					for (size_t L = (part == 0 ? 0 : 1); L < (part == 0 ? std::min<size_t>(1, r.diagnostics.levels.size()) : r.diagnostics.levels.size()); ++L)
					{
						const Level& a{ r.diagnostics.levels[L] };
						calls += a.emitCallsBySize[b];
						clusters += a.clustersBySize[b];
						lb += a.clustersLowerBoundBySize[b];
						partialClusters += a.clustersPartialBySize[b];
					}
					std::printf("[sweep] %s %s size>=%u calls %llu clusters %llu lowerBound %llu (excess %llu) partial %llu\n", variant.name,
						part == 0 ? "LOD0" : "parents", Level::kEmitCallSizeLowerEdges[b], calls, clusters, lb, clusters - std::min(clusters, lb), partialClusters);
				}
			}
		}
	}

	TEST_P(MeshletClusterSweep, DISABLED_AllPlainMeshes)
	{
		const ClusterSweepVariant& variant{ GetParam() };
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
		DagLevelCookResult total{};
		for (const DagLevelEntry& e : entries)
		{
			RenderMeshData source{};
			const std::u8string path{ e.path.u8string() };
			ASSERT_TRUE(ReadMeshAssetFile(path.c_str(), source));
			RenderMeshData mesh{ source };
			DagLevelCookResult r{};
			// cook の既定 = 構造体の既定(MeshCookHostApi.cpp の kCookMeshletOptions は既定のまま。実験の上書きを入れたらここも合わせる)。
			MeshletBuildOptions options{};
			options.clusterPartitioning = variant.partitioning;
			options.lod0ClusterPartitioning = variant.lod0;
			options.spatialMinTriangles = variant.spatialMinTriangles;
			options.spatialFillWeight = variant.spatialFillWeight;
			options.fillAwareFillWeight = variant.fillAwareFillWeight;
			options.fillAwareConnectivityWeight = variant.fillAwareConnectivityWeight;
			options.fillAwareGreedyLeafClusters = variant.fillAwareGreedyLeafClusters;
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
			AccumulateDagLevelResult(total, r);
		}
		PrintClusterSweep(variant, total);
	}

	INSTANTIATE_TEST_SUITE_P(MeshletCookedAssetAudit, MeshletClusterSweep, testing::ValuesIn(kClusterSweepVariants),
		[](const testing::TestParamInfo<ClusterSweepVariant>& info) { return std::string{ info.param.name }; });

	// 頂点を動かす簡約(MeshletCookQuality.md §16)の誤差の監査(合否なし・opt-in)。cook 済みの StaticMesh(植生を除く)を LOD0 の三角形数の
	// 降順に選び、元の資産(Assets の取り込み済みジオメトリ)から変種ごとに cook し直して、DAG の段ごとに:
	//   (1) グループの誤差(累積。LOD 選択に使う値)÷ 実際のずれ(グループが作った三角形の標本から、グループが覆う LOD0 の三角形の面までの
	//       距離の P99。段 2 以上の「覆う LOD0」は子のグループの覆う範囲の和 = 上位集合なので、逆向きは段 1 だけ測って並べる)
	//   (2) 段の誤差を決めた項(簡約 / sloppy / 辺の上限 / 部品)の件数(cook 診断)
	//   (3) 固定された位置の割合(サブメッシュ境界 + グループ境界)と、足した頂点の数(cook 診断)
	// を印字する。標本は 1 方向 1 グループあたり最大 kMaxSamples 点、最近傍は一様格子(セル数は三角形数の 2 倍まで・各軸 48 まで)。メッシュは 1 つずつ。
	// 動かす: Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=MeshletCookedAssetAudit.DISABLED_VertexUpdateErrorAudit*
	namespace vertex_update_audit
	{
		constexpr size_t kMaxSamples{ 4000 };
		constexpr uint64_t kMaxLod0Triangles{ 200000 };

		struct V3d final
		{
			double x, y, z;
		};
		[[nodiscard]] V3d Sub(const V3d& a, const V3d& b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
		[[nodiscard]] double Dot(const V3d& a, const V3d& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

		// 点 p から三角形 abc への距離の 2 乗(最近点。Ericson "Real-Time Collision Detection" 5.1.5)。
		[[nodiscard]] double PointTriangleDistanceSq(const V3d& p, const V3d& a, const V3d& b, const V3d& c)
		{
			const V3d ab{ Sub(b, a) }, ac{ Sub(c, a) }, ap{ Sub(p, a) };
			const double d1{ Dot(ab, ap) }, d2{ Dot(ac, ap) };
			const auto distSq = [&](const V3d& q) { const V3d d{ Sub(p, q) }; return Dot(d, d); };
			if (d1 <= 0.0 && d2 <= 0.0)
			{
				return distSq(a);
			}
			const V3d bp{ Sub(p, b) };
			const double d3{ Dot(ab, bp) }, d4{ Dot(ac, bp) };
			if (d3 >= 0.0 && d4 <= d3)
			{
				return distSq(b);
			}
			const double vc{ d1 * d4 - d3 * d2 };
			if (vc <= 0.0 && d1 >= 0.0 && d3 <= 0.0)
			{
				const double v{ d1 / (d1 - d3) };
				return distSq({ a.x + v * ab.x, a.y + v * ab.y, a.z + v * ab.z });
			}
			const V3d cp{ Sub(p, c) };
			const double d5{ Dot(ab, cp) }, d6{ Dot(ac, cp) };
			if (d6 >= 0.0 && d5 <= d6)
			{
				return distSq(c);
			}
			const double vb{ d5 * d2 - d1 * d6 };
			if (vb <= 0.0 && d2 >= 0.0 && d6 <= 0.0)
			{
				const double w{ d2 / (d2 - d6) };
				return distSq({ a.x + w * ac.x, a.y + w * ac.y, a.z + w * ac.z });
			}
			const double va{ d3 * d6 - d5 * d4 };
			if (va <= 0.0 && (d4 - d3) >= 0.0 && (d5 - d6) >= 0.0)
			{
				const double w{ (d4 - d3) / ((d4 - d3) + (d5 - d6)) };
				return distSq({ b.x + w * (c.x - b.x), b.y + w * (c.y - b.y), b.z + w * (c.z - b.z) });
			}
			const double denom{ 1.0 / (va + vb + vc) };
			const double v{ vb * denom }, w{ vc * denom };
			return distSq({ a.x + ab.x * v + ac.x * w, a.y + ab.y * v + ac.y * w, a.z + ab.z * v + ac.z * w });
		}

		[[nodiscard]] V3d PositionOf(const RenderMeshData& mesh, const uint32_t v)
		{
			const float* const p{ mesh.vertices[v].position };
			return { p[0], p[1], p[2] };
		}

		// 三角形列(index 3 つ組)の一様格子。
		class TriangleGrid final
		{
		public:
			TriangleGrid(const RenderMeshData& mesh, const std::vector<uint32_t>& indices) : _mesh{ mesh }, _indices{ indices }
			{
				const size_t triangles{ indices.size() / 3 };
				_lo = { DBL_MAX, DBL_MAX, DBL_MAX };
				V3d hi{ -DBL_MAX, -DBL_MAX, -DBL_MAX };
				for (const uint32_t v : indices)
				{
					const V3d p{ PositionOf(mesh, v) };
					_lo = { std::min(_lo.x, p.x), std::min(_lo.y, p.y), std::min(_lo.z, p.z) };
					hi = { std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z) };
				}
				const double ext[3]{ std::max(hi.x - _lo.x, 1.0e-6), std::max(hi.y - _lo.y, 1.0e-6), std::max(hi.z - _lo.z, 1.0e-6) };
				const double volume{ ext[0] * ext[1] * ext[2] };
				const double targetCells{ std::max<double>(1.0, 2.0 * static_cast<double>(triangles)) };
				double cell{ std::cbrt(volume / targetCells) };
				cell = std::max(cell, std::max({ ext[0], ext[1], ext[2] }) / 48.0);
				_cell = cell;
				for (uint32_t k = 0; k < 3; ++k)
				{
					_dims[k] = std::clamp<int32_t>(static_cast<int32_t>(std::ceil(ext[k] / cell)), 1, 48);
				}
				_cells.resize(static_cast<size_t>(_dims[0]) * _dims[1] * _dims[2]);
				for (uint32_t t = 0; t < triangles; ++t)
				{
					V3d tlo{ DBL_MAX, DBL_MAX, DBL_MAX }, thi{ -DBL_MAX, -DBL_MAX, -DBL_MAX };
					for (uint32_t c = 0; c < 3; ++c)
					{
						const V3d p{ PositionOf(mesh, indices[t * 3 + c]) };
						tlo = { std::min(tlo.x, p.x), std::min(tlo.y, p.y), std::min(tlo.z, p.z) };
						thi = { std::max(thi.x, p.x), std::max(thi.y, p.y), std::max(thi.z, p.z) };
					}
					const std::array<int32_t, 3> a{ CellOf(tlo) }, b{ CellOf(thi) };
					for (int32_t z = a[2]; z <= b[2]; ++z)
					{
						for (int32_t y = a[1]; y <= b[1]; ++y)
						{
							for (int32_t x = a[0]; x <= b[0]; ++x)
							{
								_cells[Index(x, y, z)].push_back(t);
							}
						}
					}
				}
			}

			[[nodiscard]] double DistanceTo(const V3d& p) const
			{
				const std::array<int32_t, 3> c{ CellOf(p) };
				// リング r のセルの点は p から (r − 1) × セル以上離れている(p が格子の外でもこの下限は成り立つ)。
				double best{ DBL_MAX };
				const int32_t maxRing{ std::max({ _dims[0], _dims[1], _dims[2] }) };
				for (int32_t r = 0; r <= maxRing; ++r)
				{
					const double ringMin{ std::max(0.0, static_cast<double>(r - 1)) * _cell };
					if (best < DBL_MAX && std::sqrt(best) <= ringMin)
					{
						break;
					}
					for (int32_t z = c[2] - r; z <= c[2] + r; ++z)
					{
						for (int32_t y = c[1] - r; y <= c[1] + r; ++y)
						{
							for (int32_t x = c[0] - r; x <= c[0] + r; ++x)
							{
								if (std::max({ std::abs(x - c[0]), std::abs(y - c[1]), std::abs(z - c[2]) }) != r)
								{
									continue;
								}
								if (x < 0 || y < 0 || z < 0 || x >= _dims[0] || y >= _dims[1] || z >= _dims[2])
								{
									continue;
								}
								for (const uint32_t t : _cells[Index(x, y, z)])
								{
									best = std::min(best, PointTriangleDistanceSq(p, PositionOf(_mesh, _indices[t * 3]), PositionOf(_mesh, _indices[t * 3 + 1]),
										PositionOf(_mesh, _indices[t * 3 + 2])));
								}
							}
						}
					}
				}
				return best < DBL_MAX ? std::sqrt(best) : 0.0;
			}

		private:
			[[nodiscard]] std::array<int32_t, 3> CellOf(const V3d& p) const
			{
				const double d[3]{ p.x - _lo.x, p.y - _lo.y, p.z - _lo.z };
				std::array<int32_t, 3> out{};
				for (uint32_t k = 0; k < 3; ++k)
				{
					out[k] = std::clamp<int32_t>(static_cast<int32_t>(std::floor(d[k] / _cell)), 0, _dims[k] - 1);
				}
				return out;
			}
			[[nodiscard]] size_t Index(const int32_t x, const int32_t y, const int32_t z) const
			{
				return (static_cast<size_t>(z) * _dims[1] + y) * _dims[0] + x;
			}

			const RenderMeshData& _mesh;
			const std::vector<uint32_t>& _indices;
			V3d _lo{};
			double _cell{ 1.0 };
			int32_t _dims[3]{ 1, 1, 1 };
			std::vector<std::vector<uint32_t>> _cells{};
		};

		// from の標本(頂点・辺の中点・重心。三角形を間引いて最大 kMaxSamples 点)から to の面までの距離。
		void SampleDistances(const RenderMeshData& mesh, const std::vector<uint32_t>& from, const TriangleGrid& to, std::vector<double>& out)
		{
			const size_t triangles{ from.size() / 3 };
			const size_t stride{ std::max<size_t>(1, triangles * 7 / kMaxSamples + 1) };
			for (size_t t = 0; t < triangles; t += stride)
			{
				const V3d a{ PositionOf(mesh, from[t * 3]) }, b{ PositionOf(mesh, from[t * 3 + 1]) }, c{ PositionOf(mesh, from[t * 3 + 2]) };
				const V3d samples[7]{ a, b, c, { (a.x + b.x) * 0.5, (a.y + b.y) * 0.5, (a.z + b.z) * 0.5 }, { (b.x + c.x) * 0.5, (b.y + c.y) * 0.5, (b.z + c.z) * 0.5 },
					{ (c.x + a.x) * 0.5, (c.y + a.y) * 0.5, (c.z + a.z) * 0.5 }, { (a.x + b.x + c.x) / 3.0, (a.y + b.y + c.y) / 3.0, (a.z + b.z + c.z) / 3.0 } };
				for (const V3d& s : samples)
				{
					out.push_back(to.DistanceTo(s));
				}
			}
		}

		[[nodiscard]] double Percentile(std::vector<double> v, const double q)
		{
			if (v.empty())
			{
				return 0.0;
			}
			const size_t k{ std::min(v.size() - 1, static_cast<size_t>(q * static_cast<double>(v.size()))) };
			std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(k), v.end());
			return v[k];
		}

		// 監査の対象: cook 済みの StaticMesh(植生を除く。LOD0 の三角形数の降順)と、元の資産(Assets/ の .znasset。ヘッダの asset GUID で対応づける)。
		struct AuditEntry final
		{
			std::filesystem::path cooked{};
			uint64_t lod0Triangles{ 0 };
			Guid guid{};
		};
		struct AuditSources final
		{
			std::vector<AuditEntry> entries{};
			std::map<std::string, std::filesystem::path> sourceOf{};
		};
		[[nodiscard]] AuditSources CollectAuditSources(const std::filesystem::path& cookedDir)
		{
			// cook 済み → 元の資産(Assets/ の .znasset。ヘッダの asset GUID で対応づける)。
			const std::filesystem::path assetsDir{ cookedDir.parent_path().parent_path() / "Assets" };
			AuditSources out{};
			std::vector<AuditEntry>& entries{ out.entries };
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
				if (!ReadMeshAssetFile(path.c_str(), loaded) || !loaded.view.foliage.empty())
				{
					continue; // 植生(集合体)は頂点を動かす簡約を使わない
				}
				entries.push_back(AuditEntry{ entry.path(), loaded.view.streaming.paged ? loaded.view.streaming.lod0TriangleCount : loaded.view.indices.size() / 3,
					header->assetGuid });
			}
			std::sort(entries.begin(), entries.end(), [](const AuditEntry& a, const AuditEntry& b) { return a.lod0Triangles > b.lod0Triangles; });
			std::map<std::string, std::filesystem::path>& sourceOf{ out.sourceOf };
			std::error_code ec{};
			for (std::filesystem::recursive_directory_iterator it{ assetsDir, ec }, end{}; it != end; it.increment(ec))
			{
				if (ec || !it->is_regular_file() || it->path().extension() != L".znasset")
				{
					continue;
				}
				const std::u8string path{ it->path().u8string() };
				const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path.c_str()) };
				if (header)
				{
					sourceOf[GuidHexOf(it->path())] = it->path();
				}
			}
			return out;
		}

		void Run(const size_t meshCount)
		{
			const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
			if (cookedDir.empty())
			{
				GTEST_SKIP() << "Cooked ディレクトリなし";
			}
			const AuditSources sources{ CollectAuditSources(cookedDir) };
			const std::vector<AuditEntry>& entries{ sources.entries };
			const std::map<std::string, std::filesystem::path>& sourceOf{ sources.sourceOf };
			struct Variant final
			{
				const char* name;
				uint32_t fromLevel;
				float normalWeight;
			};
			const Variant variants[]{ { "V3", 0, 0.25f }, { "U1n50", 1, 0.5f }, { "U1n25", 1, 0.25f } };
			constexpr uint32_t kLevels{ 12 };
			struct LevelSum final
			{
				uint64_t groups{ 0 };
				uint64_t triangles{ 0 };
				uint64_t coverageTriangles{ 0 }; // グループが覆う LOD0 の三角形の和(段ごとに LOD0 全体と同程度になるはず)
				std::vector<double> genToCov99{}; // 作った三角形 → 覆う LOD0 の P99 ÷ 半径
				std::vector<double> covToGen99{}; // 覆う LOD0 → 作った三角形の P99 ÷ 半径
				std::vector<double> ratio99{};  // グループの誤差 ÷ 実際の P99
				std::vector<double> ratioMax{}; // グループの誤差 ÷ 実際の最大
				std::vector<double> actual99{}; // 実際の P99 ÷ グループ球の半径
				std::vector<double> reported{}; // グループの誤差 ÷ グループ球の半径
			};
			std::map<std::string, std::array<LevelSum, kLevels>> sums{};
			std::map<std::string, MeshletBuildDiagnostics> diags{};
			size_t done{ 0 };
			for (const AuditEntry& e : entries)
			{
				if (done >= meshCount)
				{
					break;
				}
				if (e.lod0Triangles > kMaxLod0Triangles)
				{
					continue; // 作業メモリを 1 GB 前後に抑える(200 万三角形級で 2 GB を超えた)
				}
				const std::string hex{ GuidHexOf(e.cooked) };
				std::printf("[vuaudit] start %s LOD0 %llu tris\n", hex.c_str(), e.lod0Triangles);
				std::fflush(stdout);
				const auto source{ sourceOf.find(hex) };
				if (source == sourceOf.end())
				{
					std::printf("[vuaudit] %s: 元の資産が見つからない(飛ばす)\n", hex.c_str());
					continue;
				}
				++done;
				for (const Variant& variant : variants)
				{
					RenderMeshData mesh{};
					const std::u8string sourcePath{ source->second.u8string() };
					ASSERT_TRUE(ReadImportedMeshGeometryFromAsset(sourcePath.c_str(), mesh)) << reinterpret_cast<const char*>(sourcePath.c_str());
					MeshletBuildOptions options{};
					options.vertexUpdateFromLevel = variant.fromLevel;
					options.vertexUpdateNormalWeight = variant.normalWeight;
					options.diagnostics = &diags[variant.name];
					std::printf("[vuaudit]   %s read: vertices %zu triangles %zu\n", variant.name, mesh.vertices.size(), mesh.indices.size() / 3);
					std::fflush(stdout);
					BuildMeshlets(mesh, options);
					std::printf("[vuaudit]   %s built: groups %zu clusters %zu\n", variant.name, mesh.dagGroups.size(), mesh.meshlets.size());
					std::fflush(stdout);
					const uint32_t lod0Count{ mesh.meshletLods.empty() ? 0u : mesh.meshletLods.front().meshletCount };
					const auto clusterTriangles = [&](const uint32_t m, std::vector<uint32_t>& out)
					{
						const StaticMeshMeshlet& meshlet{ mesh.meshlets[m] };
						const uint32_t triCount{ (meshlet.counts >> 8) & 0xFFu };
						for (uint32_t t = 0; t < triCount; ++t)
						{
							const uint32_t packed{ mesh.meshletTriangles[meshlet.triangleOffset + t] };
							for (uint32_t k = 0; k < 3; ++k)
							{
								out.push_back(mesh.meshletVertices[meshlet.vertexOffset + ((packed >> (8 * k)) & 0xFFu)]);
							}
						}
					};
					// グループが覆う LOD0 の三角形(子のグループは親より前に積まれる)。
					// グループが覆う LOD0 のクラスタ(番号の集合。子のグループの集合の和を重複なしで持つ = DAG が分かれて再び合流しても同じクラスタを
					// 二重に数えない)。距離を測るときだけ三角形に展開する。
					std::vector<std::vector<uint32_t>> coverageClusters(mesh.dagGroups.size());
					for (uint32_t g = 0; g < static_cast<uint32_t>(mesh.dagGroups.size()); ++g)
					{
						std::vector<uint32_t>& clusters{ coverageClusters[g] };
						for (const uint32_t member : mesh.dagGroups[g].members)
						{
							if (member < lod0Count)
							{
								clusters.push_back(member);
							}
							else if (const uint32_t child{ mesh.meshletChildGroup[member] }; child != kNoMeshletDagGroup && child < g)
							{
								clusters.insert(clusters.end(), coverageClusters[child].begin(), coverageClusters[child].end());
							}
						}
						std::sort(clusters.begin(), clusters.end());
						clusters.erase(std::unique(clusters.begin(), clusters.end()), clusters.end());
						std::vector<uint32_t> coverage{};
						for (const uint32_t cluster : clusters)
						{
							clusterTriangles(cluster, coverage);
						}
						const MeshletDagGroup& group{ mesh.dagGroups[g] };
						std::vector<uint32_t> generated{};
						for (const uint32_t m : group.generated)
						{
							clusterTriangles(m, generated);
						}
						std::vector<double> distances{};
						std::vector<double> genToCov{};
						std::vector<double> covToGen{};
						{
							const TriangleGrid toCoverage{ mesh, coverage };
							SampleDistances(mesh, generated, toCoverage, genToCov);
						}
						// 逆向き(覆う LOD0 → 作った三角形)は段 1 だけ測る: 段 2 以上の「覆う LOD0」は子のグループの覆う範囲の和 = 実際より広い上位集合
						// (子のグループが作ったクラスタの一部だけがこのグループに入る)ので、逆向きは過大になる。順向きは上位集合の面までの距離 = LOD0 の
						// 近くの面までの距離で、元の面からのずれとして使える。
						if (group.level == 0)
						{
							const TriangleGrid toGenerated{ mesh, generated };
							SampleDistances(mesh, coverage, toGenerated, covToGen);
						}
						distances = genToCov;
						const double p99{ Percentile(distances, 0.99) };
						const double maxDistance{ distances.empty() ? 0.0 : *std::max_element(distances.begin(), distances.end()) };
						LevelSum& s{ sums[variant.name][std::min<uint32_t>(group.level + 1, kLevels - 1)] };
						++s.groups;
						s.triangles += generated.size() / 3;
						s.coverageTriangles += coverage.size() / 3;
						const double radius{ std::max(static_cast<double>(group.radius), 1.0e-9) };
						s.genToCov99.push_back(Percentile(genToCov, 0.99) / radius);
						s.covToGen99.push_back(Percentile(covToGen, 0.99) / radius);
						s.actual99.push_back(p99 / radius);
						s.reported.push_back(group.error / radius);
						if (p99 > 0.0)
						{
							s.ratio99.push_back(group.error / p99);
						}
						if (maxDistance > 0.0)
						{
							s.ratioMax.push_back(group.error / maxDistance);
						}
					}
					std::printf("[vuaudit] %s %s LOD0 %llu tris groups %zu vertices +%llu\n", variant.name, hex.c_str(), e.lod0Triangles, mesh.dagGroups.size(),
						options.diagnostics->vertexUpdateKeptVertices);
					std::fflush(stdout);
				}
			}
			for (const Variant& variant : variants)
			{
				const MeshletBuildDiagnostics& diagnostics{ diags[variant.name] };
				std::printf("[vuaudit] == %s(%zu メッシュ)頂点の増分 %llu ==\n", variant.name, done, diagnostics.vertexUpdateKeptVertices);
				for (uint32_t L = 1; L < kLevels; ++L)
				{
					const LevelSum& s{ sums[variant.name][L] };
					if (s.groups == 0)
					{
						continue;
					}
					const MeshletBuildLevelDiagnostics a{ L < diagnostics.levels.size() ? diagnostics.levels[L] : MeshletBuildLevelDiagnostics{} };
					const double positions{ a.uniquePositions > 0 ? 100.0 / static_cast<double>(a.uniquePositions) : 0.0 };
					std::printf("[vuaudit] %s L%u coverage tris %llu | P99/r gen->cov med %.4g cov->gen med %.4g\n", variant.name, L, s.coverageTriangles,
						Percentile(s.genToCov99, 0.5), Percentile(s.covToGen99, 0.5));
					std::printf("[vuaudit] %s L%u groups %llu tris %llu | err/P99 med %.2f (p10 %.2f p90 %.2f) err/max med %.2f | P99/r med %.4g err/r med %.4g"
						" | stepErr simp/sloppy/edge/prune/disc/other %llu/%llu/%llu/%llu/%llu/%llu | lock submesh %.1f%% border %.1f%% | upd grp %llu +verts %llu (%.1f%% of positions)\n",
						variant.name, L, s.groups, s.triangles, Percentile(s.ratio99, 0.5), Percentile(s.ratio99, 0.1), Percentile(s.ratio99, 0.9),
						Percentile(s.ratioMax, 0.5), Percentile(s.actual99, 0.5), Percentile(s.reported, 0.5),
						a.stepErrorFromSimplify, a.stepErrorFromSloppy, a.stepErrorEdgeCapped, a.stepErrorFromPrune, a.stepErrorFromDiscontinuity, a.stepErrorOther,
						static_cast<double>(a.lockedSubmeshBorder) * positions, static_cast<double>(a.lockedGroupBorder) * positions,
						a.groupsVertexUpdated, a.vertexUpdateAppendedVertices, static_cast<double>(a.vertexUpdateAppendedVertices) * positions);
				}
			}
		}
	}

	// 頂点を動かす簡約の cook 診断(合否なし・opt-in。§16): cook 済みの StaticMesh(植生を除く)全部を元の資産から cook し直し、頂点の増分と、
	// メッシュの開いた縁の頂点が動いた資産の数・最大移動量(縁は固定しない = 2026-10-13 ユーザー決定。参考の数字)を変種ごとに印字する。
	// 動かす: Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=MeshletCookedAssetAudit.DISABLED_VertexUpdateCookStatistics
	TEST(MeshletCookedAssetAudit, DISABLED_VertexUpdateCookStatistics)
	{
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		if (cookedDir.empty())
		{
			GTEST_SKIP() << "Cooked ディレクトリなし";
		}
		const vertex_update_audit::AuditSources sources{ vertex_update_audit::CollectAuditSources(cookedDir) };
		for (const auto& [name, fromLevel, normalWeight] : { std::tuple<const char*, uint32_t, float>{ "U1n50", 1u, 0.5f },
			std::tuple<const char*, uint32_t, float>{ "U1n25", 1u, 0.25f } })
		{
			uint64_t meshes{ 0 }, sourceVertices{ 0 }, keptVertices{ 0 }, meshesWithBorderMoves{ 0 }, borderMoved{ 0 }, missing{ 0 };
			struct Worst final
			{
				double move{ 0.0 };
				double diagonal{ 0.0 };
				std::string hex{};
			};
			std::vector<Worst> worst{};
			for (const vertex_update_audit::AuditEntry& e : sources.entries)
			{
				const std::string hex{ GuidHexOf(e.cooked) };
				const auto source{ sources.sourceOf.find(hex) };
				if (source == sources.sourceOf.end())
				{
					++missing;
					continue;
				}
				RenderMeshData mesh{};
				const std::u8string sourcePath{ source->second.u8string() };
				if (!ReadImportedMeshGeometryFromAsset(sourcePath.c_str(), mesh))
				{
					++missing;
					continue;
				}
				MeshletBuildDiagnostics diagnostics{};
				MeshletBuildOptions options{};
				options.vertexUpdateFromLevel = fromLevel;
				options.vertexUpdateNormalWeight = normalWeight;
				options.diagnostics = &diagnostics;
				const size_t before{ mesh.vertices.size() };
				BuildMeshlets(mesh, options);
				++meshes;
				sourceVertices += before;
				keptVertices += diagnostics.vertexUpdateKeptVertices;
				uint64_t moved{ 0 };
				double maxMove{ 0.0 };
				for (const MeshletBuildLevelDiagnostics& level : diagnostics.levels)
				{
					moved += level.vertexUpdateOpenBorderMoved;
					maxMove = std::max(maxMove, level.vertexUpdateOpenBorderMaxMove);
				}
				borderMoved += moved;
				if (moved > 0)
				{
					++meshesWithBorderMoves;
					const double dx{ mesh.boundsMax.GetX() - mesh.boundsMin.GetX() }, dy{ mesh.boundsMax.GetY() - mesh.boundsMin.GetY() },
						dz{ mesh.boundsMax.GetZ() - mesh.boundsMin.GetZ() };
					worst.push_back(Worst{ maxMove, std::sqrt(dx * dx + dy * dy + dz * dz), hex });
				}
			}
			std::sort(worst.begin(), worst.end(), [](const Worst& a, const Worst& b) { return a.move > b.move; });
			std::printf("[vucook] %s: meshes %llu (元の資産なし %llu) 頂点 %llu → +%llu (%.1f%%) | 開いた縁の頂点が動いた資産 %llu(頂点 %llu)\n", name, meshes, missing,
				sourceVertices, keptVertices, sourceVertices > 0 ? 100.0 * static_cast<double>(keptVertices) / static_cast<double>(sourceVertices) : 0.0,
				meshesWithBorderMoves, borderMoved);
			for (size_t i = 0; i < worst.size() && i < 10; ++i)
			{
				std::printf("[vucook] %s   縁の最大移動 %.4g m(対角 %.4g m の %.3f%%)%s\n", name, worst[i].move, worst[i].diagonal,
					worst[i].diagonal > 0.0 ? 100.0 * worst[i].move / worst[i].diagonal : 0.0, worst[i].hex.c_str());
			}
		}
	}

	TEST(MeshletCookedAssetAudit, DISABLED_VertexUpdateErrorAuditOne)
	{
		vertex_update_audit::Run(1);
	}

	TEST(MeshletCookedAssetAudit, DISABLED_VertexUpdateErrorAuditTop10)
	{
		vertex_update_audit::Run(10);
	}
	// §51.12: cooked の product(StaticMesh)の byte の内訳を、指定ディレクトリごとに合計する(cook の変種の実データ比較。運用中の Cooked は読むだけ)。
	// 依頼 = Samples/Sandbox/Saved/MeshletCookedDirsRequest.txt の各行「<名前> <cooked ディレクトリ>」。
	// disk = product の中の列(頂点 fp32 48 B・追加属性 12 B・LOD0 index 4 B・クラスタの頂点参照 4 B・三角形 4 B・クラスタ見出し・cull・LOD・箱・木)、
	// other = ファイルの大きさ − 列の和(封筒・マテリアル・コリジョン・bulk 見出しなど)。gpu = 非ページ化の実行時の形(頂点 16 B + 追加属性 8 B + 参照 4 B + 三角形 4 B + 見出し + cull)。
	// 動かす: Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=MeshletCookedAssetAudit.DISABLED_CookedMeshBytesOfDirs
	TEST(MeshletCookedAssetAudit, DISABLED_CookedMeshBytesOfDirs)
	{
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		if (cookedDir.empty())
		{
			GTEST_SKIP() << "Cooked ディレクトリなし";
		}
		std::ifstream request{ cookedDir.parent_path().parent_path() / "Saved" / "MeshletCookedDirsRequest.txt" };
		if (!request)
		{
			GTEST_SKIP() << "MeshletCookedDirsRequest.txt が無い";
		}
		std::string line{};
		while (std::getline(request, line))
		{
			std::istringstream fields{ line };
			std::string name{}, dir{};
			if (!(fields >> name >> dir))
			{
				continue;
			}
			uint64_t files{ 0 }, fileBytes{ 0 }, vertices{ 0 }, attributes{ 0 }, indices{ 0 }, refs{ 0 }, tris{ 0 }, meshlets{ 0 }, cull{ 0 }, lods{ 0 }, boxes{ 0 }, tree{ 0 }, lod0Tris{ 0 };
			for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator{ std::filesystem::path{ dir } })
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
				const RenderMeshView& v{ loaded.view };
				++files;
				fileBytes += static_cast<uint64_t>(entry.file_size());
				vertices += v.vertices.size();
				attributes += v.vertexAttributes.size();
				indices += v.indices.size();
				refs += v.meshletVertices.size();
				tris += v.meshletTriangles.size();
				meshlets += v.meshlets.size();
				cull += v.meshletCullInfo.size();
				lods += v.meshletLods.size();
				boxes += v.meshletBoxes.size();
				tree += v.meshletHierarchy.size();
				lod0Tris += v.indices.size() / 3;
			}
			const uint64_t diskColumns{ vertices * sizeof(StaticMeshVertex) + attributes * sizeof(StaticMeshVertexAttributes) + indices * 4u + refs * 4u + tris * 4u
				+ meshlets * sizeof(StaticMeshMeshlet) + cull * sizeof(MeshletCullInfo) + lods * sizeof(StaticMeshMeshletLod) + boxes * sizeof(MeshletOcclusionBox) + tree * 4u };
			const uint64_t gpu{ vertices * kPackedMeshVertexStride + attributes * kPackedMeshVertexAttributeStride + refs * 4u + tris * 4u + meshlets * sizeof(StaticMeshMeshlet)
				+ cull * sizeof(MeshletCullInfo) };
			std::printf("[cookbytes] %s | meshes %" PRIu64 " file %" PRIu64 " B | vertices %" PRIu64 " (%" PRIu64 " B fp32) attributes %" PRIu64 " (%" PRIu64 " B) lod0 indices %" PRIu64 " (%" PRIu64 " B) refs %" PRIu64 " (%" PRIu64 " B) tris %" PRIu64 " (%" PRIu64 " B) "
						"meshlets %" PRIu64 " (%" PRIu64 " B) cull %" PRIu64 " B lods %" PRIu64 " B boxes %" PRIu64 " B tree %" PRIu64 " B | columns %" PRIu64 " B other %" PRIu64 " B | gpu(non-paged) %" PRIu64 " B = verts %" PRIu64 " + attrs %" PRIu64 " + refs %" PRIu64 " + tris %" PRIu64 " + headers %" PRIu64 "\n",
				name.c_str(), static_cast<uint64_t>(files), static_cast<uint64_t>(fileBytes), static_cast<uint64_t>(vertices),
				static_cast<uint64_t>(vertices * sizeof(StaticMeshVertex)), static_cast<uint64_t>(attributes), static_cast<uint64_t>(attributes * sizeof(StaticMeshVertexAttributes)),
				static_cast<uint64_t>(indices), static_cast<uint64_t>(indices * 4u), static_cast<uint64_t>(refs), static_cast<uint64_t>(refs * 4u),
				static_cast<uint64_t>(tris), static_cast<uint64_t>(tris * 4u), static_cast<uint64_t>(meshlets), static_cast<uint64_t>(meshlets * sizeof(StaticMeshMeshlet)),
				static_cast<uint64_t>(cull * sizeof(MeshletCullInfo)), static_cast<uint64_t>(lods * sizeof(StaticMeshMeshletLod)), static_cast<uint64_t>(boxes * sizeof(MeshletOcclusionBox)),
				static_cast<uint64_t>(tree * 4u), static_cast<uint64_t>(diskColumns), static_cast<uint64_t>(fileBytes > diskColumns ? fileBytes - diskColumns : 0u),
				static_cast<uint64_t>(gpu), static_cast<uint64_t>(vertices * kPackedMeshVertexStride), static_cast<uint64_t>(attributes * kPackedMeshVertexAttributeStride),
				static_cast<uint64_t>(refs * 4u), static_cast<uint64_t>(tris * 4u), static_cast<uint64_t>(meshlets * sizeof(StaticMeshMeshlet) + cull * sizeof(MeshletCullInfo)));
			std::fflush(stdout);
		}
	}

	// §67: cooked の StaticMesh の中身(頂点・index・クラスタ・cull・段・箱・木)のハッシュを資産ごとに出す。2 つの木の cook 結果が
	// 封筒(版・印)以外で同じかを比べる。依頼 = MeshletCookedDirsRequest.txt(上と同じ「<名前> <cooked ディレクトリ>」)。
	// 出力 = 行「[meshhash] <名前> <ファイル名> <中身のハッシュ> lod0Tris <n> meshlets <n> lods <n> cull <ハッシュ>」。
	// 動かす: Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=MeshletCookedAssetAudit.DISABLED_CookedMeshContentHashOfDirs
	TEST(MeshletCookedAssetAudit, DISABLED_CookedMeshContentHashOfDirs)
	{
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		if (cookedDir.empty())
		{
			GTEST_SKIP() << "Cooked ディレクトリなし";
		}
		std::ifstream request{ cookedDir.parent_path().parent_path() / "Saved" / "MeshletCookedDirsRequest.txt" };
		if (!request)
		{
			GTEST_SKIP() << "MeshletCookedDirsRequest.txt が無い";
		}
		const auto fnv = [](uint64_t h, const void* data, const size_t bytes)
		{
			const auto* b{ static_cast<const uint8_t*>(data) };
			for (size_t i = 0; i < bytes; ++i)
			{
				h = (h ^ b[i]) * 1099511628211ull;
			}
			return h;
		};
		std::string line{};
		while (std::getline(request, line))
		{
			std::istringstream fields{ line };
			std::string name{}, dir{};
			if (!(fields >> name >> dir))
			{
				continue;
			}
			for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator{ std::filesystem::path{ dir } })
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
				ASSERT_TRUE(ReadMeshAssetFile(path.c_str(), loaded)) << entry.path().string();
				const RenderMeshView& v{ loaded.view };
				uint64_t h{ 14695981039346656037ull };
				h = fnv(h, v.vertices.data(), v.vertices.size() * sizeof(StaticMeshVertex));
				h = fnv(h, v.vertexAttributes.data(), v.vertexAttributes.size() * sizeof(StaticMeshVertexAttributes));
				h = fnv(h, v.indices.data(), v.indices.size() * sizeof(uint32_t));
				h = fnv(h, v.meshlets.data(), v.meshlets.size() * sizeof(StaticMeshMeshlet));
				h = fnv(h, v.meshletVertices.data(), v.meshletVertices.size() * sizeof(uint32_t));
				h = fnv(h, v.meshletTriangles.data(), v.meshletTriangles.size() * sizeof(uint32_t));
				h = fnv(h, v.meshletLods.data(), v.meshletLods.size() * sizeof(StaticMeshMeshletLod));
				h = fnv(h, v.meshletBoxes.data(), v.meshletBoxes.size() * sizeof(MeshletOcclusionBox));
				h = fnv(h, v.meshletHierarchy.data(), v.meshletHierarchy.size() * sizeof(uint32_t));
				// ページ化メッシュ: クラスタの見出しと誤差は常駐する根ブロックにある(MeshStreaming.md §4.5)。ページ本体(頂点・三角形)は読まない。
				Span<const StaticMeshMeshlet> headers{ v.meshlets };
				Span<const MeshletCullInfo> culls{ v.meshletCullInfo };
				if (v.streaming.paged)
				{
					h = fnv(h, v.streaming.rootBlock.data(), v.streaming.rootBlock.size());
					headers = Span<const StaticMeshMeshlet>{ reinterpret_cast<const StaticMeshMeshlet*>(v.streaming.rootBlock.data() + v.streaming.root.meshletViewOffset),
						v.streaming.clusterCount };
					culls = Span<const MeshletCullInfo>{ reinterpret_cast<const MeshletCullInfo*>(v.streaming.rootBlock.data() + v.streaming.root.cullInfoOffset),
						v.streaming.clusterCount };
				}
				const uint64_t cullHash{ fnv(14695981039346656037ull, culls.data(), culls.size() * sizeof(MeshletCullInfo)) };
				// §71: 段の誤差(LOD0 でない = lodError > 0 のクラスタ)の中央値と、境界の箱(資産ごとの誤差の係数の一覧の鍵)
				{
					std::vector<float> errors{};
					for (const MeshletCullInfo& c : culls)
					{
						if (c.lodError > 0.0f && c.lodError < FLT_MAX)
						{
							errors.push_back(c.lodError);
						}
					}
					std::sort(errors.begin(), errors.end());
					std::printf("[meshbox] %s %s %zu %.9g %.9g %.9g %.9g %.9g %.9g median %.9g\n", name.c_str(), entry.path().filename().string().c_str(), v.indices.size() / 3,
						static_cast<double>(v.boundsMin.GetX()), static_cast<double>(v.boundsMin.GetY()), static_cast<double>(v.boundsMin.GetZ()),
						static_cast<double>(v.boundsMax.GetX()), static_cast<double>(v.boundsMax.GetY()), static_cast<double>(v.boundsMax.GetZ()),
						errors.empty() ? 0.0 : static_cast<double>(errors[errors.size() / 2]));
				}
				std::printf("[meshhash] %s %s %016" PRIx64 " lod0Tris %zu meshlets %zu lods %zu cull %016" PRIx64 " paged %d\n", name.c_str(), entry.path().filename().string().c_str(),
					h, v.indices.size() / 3, headers.size(), v.meshletLods.size(), cullHash, v.streaming.paged ? 1 : 0);
				// 視点に依らない切り口の三角形: 誤差の閾値 ε(資産の境界の半対角線 × 係数)で lodError ≤ ε < parentError のクラスタの三角形の和。
				// 実行時の T(画素の誤差)は ε を距離で割ったものなので、同じ ε の比較 = 同じ距離・同じ T の比較。
				const float dx{ v.boundsMax.GetX() - v.boundsMin.GetX() }, dy{ v.boundsMax.GetY() - v.boundsMin.GetY() }, dz{ v.boundsMax.GetZ() - v.boundsMin.GetZ() };
				const float halfDiagonal{ 0.5f * std::sqrt(dx * dx + dy * dy + dz * dz) };
				std::printf("[meshcut] %s %s", name.c_str(), entry.path().filename().string().c_str());
				for (const float factor : { 1.0e-4f, 3.0e-4f, 1.0e-3f, 3.0e-3f, 1.0e-2f, 3.0e-2f })
				{
					const float eps{ factor * halfDiagonal };
					uint64_t cutTris{ 0 };
					for (size_t m = 0; m < headers.size() && m < culls.size(); ++m)
					{
						const MeshletCullInfo& c{ culls[m] };
						if (c.lodError <= eps && c.parentError > eps)
						{
							cutTris += (headers[m].counts >> 8) & 0xFFu;
						}
					}
					std::printf(" %" PRIu64, cutTris);
				}
				std::printf("\n");
			}
		}
		std::fflush(stdout);
	}
}
