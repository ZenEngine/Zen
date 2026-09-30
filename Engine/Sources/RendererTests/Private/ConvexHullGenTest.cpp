// Zen-MeshCookHost.dll の凸包生成 export(ZenGenerateConvexHulls)のスモークテスト。
// C# エディタと同じ C ABI を LoadLibrary/GetProcAddress で叩く(P/Invoke 契約の検証を兼ねる)。
#include <ZnCore/Containers/Span.h>
#include <ZnMeshCook/ImportedMeshGeometry.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/AssetTypeNames.h> // 正典型名 / 導出 ID
#include <cstdint>
#include <cstddef>
#include <cstdlib>
#include <gtest/gtest.h>

#include <string>
#include <windows.h>
#include <filesystem>
#include <vector>
#include <ZenTesting/TempDirectory.h>

namespace zen
{
	namespace
	{
		struct ZenConvexHullSet final
		{
			float* points;
			uint32_t pointCount;
			uint32_t* hullPointCounts;
			uint32_t hullCount;
			uint32_t* indices;         // 可視化用三角形(ハルローカル index)
			uint32_t indexCount;
			uint32_t* hullIndexCounts;
		};

		using GenerateConvexHullsFn = int(*)(const char*, int, double, int, int, uint32_t, ZenConvexHullSet*);
		using FreeConvexHullsFn = void(*)(ZenConvexHullSet*);

		/** テスト exe(binaries/win64/<config>/)から tools の cooker DLL を解決する。 */
		std::filesystem::path MeshCookHostDllPath()
		{
			wchar_t buffer[MAX_PATH]{};
			GetModuleFileNameW(nullptr, buffer, MAX_PATH);
			return std::filesystem::path{ buffer }.parent_path() / L".." / L".." / L"tools"
				/ L"Zen-MeshCookHost.dll";
		}

		/**
		* tools の cooker DLL をロードする(**プロセス内で 1 回だけ。解放しない**)。
		*
		* - `LOAD_WITH_ALTERED_SEARCH_PATH` が必須。この DLL は同じ tools ディレクトリの
		*   Zen-Core.dll / Zen-Asset.dll に依存するが、素の LoadLibrary は依存の探索に
		*   「呼び出し側 exe のディレクトリ」を使う。テスト exe は binaries/win64/<config>/ にあり、
		*   モノリシック構成でこれらの DLL を持たないため ERROR_MOD_NOT_FOUND(126)で失敗する。
		*   このフラグなら **DLL 自身のディレクトリ** が探索に使われる。
		* - **FreeLibrary してはいけない**。アンロードはローダーロックを保持したまま Zen-Core.dll の
		*   DllMain(PROCESS_DETACH)→ CRT の atexit → Tracy プロファイラのデストラクタへ入り、
		*   ワーカースレッドの join を待つ。そのスレッドは起動途中(LdrpInitializeThread)で
		*   同じローダーロックを待っているため、確実にデッドロックする(cdb で確認済み)。
		*   テストプロセスの寿命ぶん載せたままにするのが正しい(意図的なリーク)。
		*/
		HMODULE MeshCookHostModule()
		{
			static const HMODULE module{ [] {
				const std::filesystem::path dllPath{ MeshCookHostDllPath() };
				return std::filesystem::exists(dllPath)
					? LoadLibraryExW(dllPath.wstring().c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH)
					: nullptr;
			}() };
			return module;
		}

		/** 面法線で頂点複製された立方体(24 頂点/12 三角形)。ウェルドで 8 点に戻る=非多様体化の再現。 */
		RenderMeshData MakeCubeMesh(float half)
		{
			RenderMeshData mesh{};
			const float n[6][3]{ { 1,0,0 }, { -1,0,0 }, { 0,1,0 }, { 0,-1,0 }, { 0,0,1 }, { 0,0,-1 } };
			for (int face = 0; face < 6; ++face)
			{
				const float* normal{ n[face] };
				// 面の basis(axis = 法線軸、u/v = 残り 2 軸)。
				const int axis{ face / 2 };
				const int u{ (axis + 1) % 3 };
				const int v{ (axis + 2) % 3 };
				const uint32_t base{ static_cast<uint32_t>(mesh.vertices.size()) };
				for (int corner = 0; corner < 4; ++corner)
				{
					StaticMeshVertex vertex{};
					vertex.position[axis] = normal[axis] * half;
					vertex.position[u] = ((corner & 1) != 0 ? half : -half);
					vertex.position[v] = ((corner & 2) != 0 ? half : -half);
					vertex.normal[0] = normal[0];
					vertex.normal[1] = normal[1];
					vertex.normal[2] = normal[2];
					mesh.vertices.push_back(vertex);
				}
				// u×v = +axis なので、法線が負方向の面は巻き順を反転して外向きに揃える
				// (向き不整合は 2-manifold 判定で弾かれる)。
				if (normal[axis] > 0.0f)
				{
					const uint32_t quad[6]{ base, base + 1, base + 2, base + 2, base + 1, base + 3 };
					mesh.indices.insert(mesh.indices.end(), std::begin(quad), std::end(quad));
				}
				else
				{
					const uint32_t quad[6]{ base, base + 2, base + 1, base + 1, base + 2, base + 3 };
					mesh.indices.insert(mesh.indices.end(), std::begin(quad), std::end(quad));
				}
			}
			mesh.subMeshes = { StaticMeshSubMesh{ 0, static_cast<uint32_t>(mesh.indices.size()), 0 } };
			mesh.boundsMin = Vector3f{ -half, -half, -half };
			mesh.boundsMax = Vector3f{ half, half, half };
			return mesh;
		}
	}

	TEST(ConvexHullGenTest, GeneratesHullForCubeSourceAsset)
	{
		if (!std::filesystem::exists(MeshCookHostDllPath()))
		{
			GTEST_SKIP() << "Zen-MeshCookHost.dll 未ビルド: " << MeshCookHostDllPath().string();
		}

		// source .znasset(payload 空・bulk[0]=ZMGI)を仮組みする(C# importer の出力と同じ形)。
		const RenderMeshData cube{ MakeCubeMesh(1.0f) };
		const std::vector<std::byte> blob{ BuildImportedMeshGeometry(cube) };
		const zen::test::TempDirectory scratch{ "ZenConvexHullGenTest" };
		const std::u8string path{
			(scratch / "ZenConvexHullGenTest.znasset").u8string() };
		AssetFileHeader header{};
		header.assetGuid = Guid::Generate();
		header.assetTypeId = AssetTypeIds::kStaticMesh;
		header.schemaVersion = 1;
		const Span<const std::byte> bulk[]{ Span<const std::byte>{ blob } };
		ASSERT_TRUE(SaveAssetFile(path.c_str(), header, {}, bulk));

		const HMODULE dll{ MeshCookHostModule() };
		ASSERT_NE(dll, nullptr);
		const auto generate{ reinterpret_cast<GenerateConvexHullsFn>(
			GetProcAddress(dll, "ZenGenerateConvexHulls")) };
		const auto free{ reinterpret_cast<FreeConvexHullsFn>(
			GetProcAddress(dll, "ZenFreeConvexHulls")) };
		ASSERT_NE(generate, nullptr);
		ASSERT_NE(free, nullptr);

		ZenConvexHullSet set{};
		const int result{ generate(reinterpret_cast<const char*>(path.c_str()), /*mode=CoACD*/ 1,
			/*threshold*/ 0.05, /*maxHulls*/ -1, /*maxHullVertices*/ 64, /*seed*/ 0, &set) };
		std::filesystem::remove(path);
		ASSERT_EQ(result, 0);
		EXPECT_GE(set.hullCount, 1u); // 凸形状=1 ハルが理想(分解器の裁量で少数許容)
		EXPECT_LE(set.hullCount, 4u);
		ASSERT_GT(set.pointCount, 0u);
		uint32_t total{ 0 };
		for (uint32_t h = 0; h < set.hullCount; ++h)
		{
			EXPECT_GE(set.hullPointCounts[h], 4u); // ハルは最低四面体
			total += set.hullPointCounts[h];
		}
		EXPECT_EQ(total, set.pointCount);
		// 可視化用三角形: ハルごとに 3 の倍数で、index はハルローカル範囲内。
		ASSERT_GT(set.indexCount, 0u);
		uint32_t totalIndices{ 0 };
		for (uint32_t h = 0; h < set.hullCount; ++h)
		{
			EXPECT_EQ(set.hullIndexCounts[h] % 3, 0u);
			for (uint32_t i = 0; i < set.hullIndexCounts[h]; ++i)
			{
				EXPECT_LT(set.indices[totalIndices + i], set.hullPointCounts[h]);
			}
			totalIndices += set.hullIndexCounts[h];
		}
		EXPECT_EQ(totalIndices, set.indexCount);
		// 点は元 bounds(±1)近傍にある(座標系が壊れていない)。
		for (uint32_t i = 0; i < set.pointCount * 3; ++i)
		{
			EXPECT_LE(std::abs(set.points[i]), 1.2f);
		}
		free(&set);
		EXPECT_EQ(set.points, nullptr);
	}

	// SingleHull(即席モード): CoACD 非経由で全頂点の単一凸包を Jolt ビルダーで作る。ミリ秒級・
	// 大多数の小物の既定モード。キューブは 8 点 1 ハルになる。
	TEST(ConvexHullGenTest, SingleHullModeIsInstantAndExact)
	{
		if (!std::filesystem::exists(MeshCookHostDllPath()))
		{
			GTEST_SKIP() << "Zen-MeshCookHost.dll 未ビルド: " << MeshCookHostDllPath().string();
		}
		const RenderMeshData cube{ MakeCubeMesh(1.0f) };
		const std::vector<std::byte> blob{ BuildImportedMeshGeometry(cube) };
		const zen::test::TempDirectory scratch{ "ZenSingleHullTest" };
		const std::u8string path{
			(scratch / "ZenSingleHullTest.znasset").u8string() };
		AssetFileHeader header{};
		header.assetGuid = Guid::Generate();
		header.assetTypeId = AssetTypeIds::kStaticMesh;
		header.schemaVersion = 1;
		const Span<const std::byte> bulk[]{ Span<const std::byte>{ blob } };
		ASSERT_TRUE(SaveAssetFile(path.c_str(), header, {}, bulk));

		const HMODULE dll{ MeshCookHostModule() };
		ASSERT_NE(dll, nullptr);
		const auto generate{ reinterpret_cast<GenerateConvexHullsFn>(
			GetProcAddress(dll, "ZenGenerateConvexHulls")) };
		const auto free{ reinterpret_cast<FreeConvexHullsFn>(
			GetProcAddress(dll, "ZenFreeConvexHulls")) };
		ASSERT_NE(generate, nullptr);

		ZenConvexHullSet set{};
		const int result{ generate(reinterpret_cast<const char*>(path.c_str()), /*mode=SingleHull*/ 0,
			/*threshold*/ 0.05, /*maxHulls*/ -1, /*maxHullVertices*/ 256, /*seed*/ 0, &set) };
		std::filesystem::remove(path);
		ASSERT_EQ(result, 0);
		EXPECT_EQ(set.hullCount, 1u);
		EXPECT_EQ(set.pointCount, 8u); // キューブの凸包=角 8 点ぴったり
		EXPECT_GT(set.indexCount, 0u);
		free(&set);
	}

	// 非多様体(開いた一枚板)= ゲームメッシュの通常形。openvdb 前処理入りビルドの受け入れテスト:
	// preprocess "auto" がボクセル化→水密再構築してから分解するため、拒否(rc=5)ではなく成功する。
	TEST(ConvexHullGenTest, OpenPlateSucceedsViaManifoldPreprocess)
	{
		if (!std::filesystem::exists(MeshCookHostDllPath()))
		{
			GTEST_SKIP() << "Zen-MeshCookHost.dll 未ビルド: " << MeshCookHostDllPath().string();
		}

		RenderMeshData plate{};
		plate.vertices = {
			StaticMeshVertex{ { -1.0f, 0.0f, -1.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f } },
			StaticMeshVertex{ { 1.0f, 0.0f, -1.0f }, { 0.0f, 1.0f, 0.0f }, { 1.0f, 0.0f } },
			StaticMeshVertex{ { 1.0f, 0.0f, 1.0f }, { 0.0f, 1.0f, 0.0f }, { 1.0f, 1.0f } },
			StaticMeshVertex{ { -1.0f, 0.0f, 1.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 1.0f } } };
		plate.indices = { 0, 2, 1, 0, 3, 2 }; // 2 三角形のみ=全edgeが開いた境界(閉じていない)
		plate.subMeshes = { StaticMeshSubMesh{ 0, 6, 0 } };
		plate.boundsMin = Vector3f{ -1.0f, 0.0f, -1.0f };
		plate.boundsMax = Vector3f{ 1.0f, 0.0f, 1.0f };

		const std::vector<std::byte> blob{ BuildImportedMeshGeometry(plate) };
		const zen::test::TempDirectory scratch{ "ZenConvexHullGenPlate" };
		const std::u8string path{
			(scratch / "ZenConvexHullGenPlate.znasset").u8string() };
		AssetFileHeader header{};
		header.assetGuid = Guid::Generate();
		header.assetTypeId = AssetTypeIds::kStaticMesh;
		header.schemaVersion = 1;
		const Span<const std::byte> bulk[]{ Span<const std::byte>{ blob } };
		ASSERT_TRUE(SaveAssetFile(path.c_str(), header, {}, bulk));

		const HMODULE dll{ MeshCookHostModule() };
		ASSERT_NE(dll, nullptr);
		const auto generate{ reinterpret_cast<GenerateConvexHullsFn>(
			GetProcAddress(dll, "ZenGenerateConvexHulls")) };
		const auto free{ reinterpret_cast<FreeConvexHullsFn>(
			GetProcAddress(dll, "ZenFreeConvexHulls")) };
		ASSERT_NE(generate, nullptr);

		ZenConvexHullSet set{};
		const int result{ generate(reinterpret_cast<const char*>(path.c_str()), /*mode=CoACD*/ 1,
			/*threshold*/ 0.1, /*maxHulls*/ -1, /*maxHullVertices*/ 64, /*seed*/ 0, &set) };
		std::filesystem::remove(path);
		ASSERT_EQ(result, 0) << "非多様体でも前処理で成功するはず(rc=5 なら openvdb 無しビルドの疑い)";
		EXPECT_GE(set.hullCount, 1u);
		EXPECT_GT(set.pointCount, 0u);
		free(&set);
	}
}
