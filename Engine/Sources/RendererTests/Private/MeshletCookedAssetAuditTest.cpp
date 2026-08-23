#include <ZnMeshCook/RenderMesh.h>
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
		// 実行場所(exe 直起動 / リポジトリルート)どちらでも見つかるよう候補を試す。
		const std::filesystem::path candidates[]{
			L"Samples/Sandbox/Intermediate/Cooked",             // CWD = リポジトリルート
			L"../../../../Samples/Sandbox/Intermediate/Cooked", // CWD = binaries/win64/debug
		};
		std::filesystem::path cookedDir{};
		std::error_code ec{};
		for (const std::filesystem::path& candidate : candidates)
		{
			if (std::filesystem::exists(candidate, ec))
			{
				cookedDir = candidate;
				break;
			}
		}
		if (cookedDir.empty())
		{
			GTEST_SKIP() << "Cooked ディレクトリなし";
		}

		int meshCount{ 0 };
		int meshletMeshCount{ 0 };
		for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator{ cookedDir })
		{
			if (entry.path().extension() != L".znasset")
			{
				continue;
			}
			RenderMeshData mesh{};
			if (!ReadMeshAssetFile(entry.path().u8string().c_str(), mesh))
			{
				continue; // メッシュ型でない cooked(マテリアル/テクスチャ)は対象外
			}
			++meshCount;
			const std::string name{ entry.path().filename().string() };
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
		std::printf("[audit] cooked meshes=%d (meshlet 付き=%d)\n", meshCount, meshletMeshCount);
		if (meshCount == 0)
		{
			// 読めるメッシュが 0 = 頂点レイアウト昇版直後のキャッシュ全 stale(次回エディタ起動の
			// cook-on-resolve で再生成される正常状態)。cook がメッシュを作れること自体は
			// MeshletCookTest(合成メッシュ)が担保する。
			GTEST_SKIP() << "読める cooked メッシュなし(レイアウト昇版直後のキャッシュ stale)";
		}
		EXPECT_GT(meshletMeshCount, 0) << "meshlet 付き cooked メッシュが 1 つも無い";
	}
}
