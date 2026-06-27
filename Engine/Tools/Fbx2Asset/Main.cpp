// FBX → MeshDescriptor 変換ツール(Phase2: 取り込みの土台)。
// 現状: FBX を読み MeshDescriptor を構築して統計を出力する。
// 次段: MeshDescriptor を .znasset へシリアライズ(SaveAssetFile)し、StaticMeshCooker が cook する。
#include "FbxImport.h"
#include <ZnMesh/MeshDescriptor.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Memory/Memory.h>

#include <fbxsdk.h>
#include <cstdio>
#include <cstring>
#include <string>
#include <chrono>

// 各 EXE/DLL は global new/delete を zen::Memory(単一共有ヒープ)へ流す規約。
// これが無いと DLL 側で確保した STL を本 exe の既定CRTヒープで解放し、ヒープ不一致クラッシュになる。
ZEN_IMPLEMENT_MODULE_MEMORY_OVERRIDES()

namespace
{
	void TraverseNode(fbxsdk::FbxNode* node, zen::MeshDescriptor& outMesh, const zen::FbxMeshImportOptions& options)
	{
		if (node == nullptr)
		{
			return;
		}
		if (fbxsdk::FbxMesh* mesh = node->GetMesh())
		{
			zen::AppendFbxMeshToMeshDescriptor(*mesh, outMesh, options);
		}
		for (int childIndex = 0; childIndex < node->GetChildCount(); ++childIndex)
		{
			TraverseNode(node->GetChild(childIndex), outMesh, options);
		}
	}
}

int main(int argc, char** argv)
{
	if (argc < 2)
	{
		std::printf("usage: Fbx2Asset <input.fbx> [output.znasset]\n");
		std::printf("       Fbx2Asset --selftest <output.znasset>\n");
		return 1;
	}

	// FBX 無しで znasset 書き出し/bulk 往復を検証する自己テスト(三角形を出力)。
	if (argc >= 3 && std::strcmp(argv[1], "--selftest") == 0)
	{
		zen::RenderMeshData mesh{};
		mesh.vertices = {
			zen::StaticMeshVertex{ { -0.5f, -0.5f, 0.0f }, { 0, 0, 1 }, { 0, 0 } },
			zen::StaticMeshVertex{ {  0.5f, -0.5f, 0.0f }, { 0, 0, 1 }, { 1, 0 } },
			zen::StaticMeshVertex{ {  0.0f,  0.5f, 0.0f }, { 0, 0, 1 }, { 0.5f, 1 } },
		};
		mesh.indices = { 0, 1, 2 };
		mesh.subMeshes.push_back(zen::StaticMeshSubMesh{ 0, 3, 0 });
		const char8_t* outPath8{ reinterpret_cast<const char8_t*>(argv[2]) };
		const bool wrote{ zen::WriteMeshAssetFile(outPath8, zen::Guid::Generate(), mesh) };

		// 書いたものを読み戻して往復検証する。結果は終了コードで通知する(0=往復OK)。
		zen::RenderMeshData back{};
		const bool read{ zen::ReadMeshAssetFile(outPath8, back) };
		const bool roundTrip{ wrote && read
			&& back.vertices.size() == 3 && back.indices.size() == 3 && back.subMeshes.size() == 1 };
		std::printf("selftest wrote=%d read=%d roundTrip=%d\n", wrote ? 1 : 0, read ? 1 : 0, roundTrip ? 1 : 0);
		return roundTrip ? 0 : 10; // 10 = 往復失敗(FBX パスの 2/3 と区別)
	}

	// 段階ログは即時フラッシュする(パイプ/リダイレクト下でもどこで止まったか分かるように)。
	std::setvbuf(stdout, nullptr, _IONBF, 0);

	// 段階タイマ(前段からの経過 ms を表示。どの段が主因か計測する)。
	auto stageClock = std::chrono::steady_clock::now();
	const auto stageMs = [&stageClock]() -> double
	{
		const auto now = std::chrono::steady_clock::now();
		const double ms{ std::chrono::duration<double, std::milli>(now - stageClock).count() };
		stageClock = now;
		return ms;
	};

	std::printf("[1/6] init FBX SDK\n");
	fbxsdk::FbxManager* manager = fbxsdk::FbxManager::Create();
	fbxsdk::FbxIOSettings* ioSettings = fbxsdk::FbxIOSettings::Create(manager, IOSROOT);
	manager->SetIOSettings(ioSettings);

	std::printf("[2/6] open %s\n", argv[1]);
	fbxsdk::FbxImporter* importer = fbxsdk::FbxImporter::Create(manager, "");
	if (!importer->Initialize(argv[1], -1, manager->GetIOSettings()))
	{
		std::printf("[error] FBX initialize failed: %s\n", importer->GetStatus().GetErrorString());
		manager->Destroy();
		return 2;
	}

	stageMs(); // ここまで(init+open)の計測開始点をリセット
	std::printf("[3/6] import scene\n");
	fbxsdk::FbxScene* scene = fbxsdk::FbxScene::Create(manager, "scene");
	importer->Import(scene);
	importer->Destroy();
	std::printf("    import: %.0f ms\n", stageMs());

	// 三角形化は FBX SDK の Triangulate を使わない(Sponza で ~85s と激遅)。多角形は MeshDescriptor へ
	// そのまま取り込み、BuildRenderMesh 側でファン分割する(凸多角形前提。凹対応が要れば後で自前実装)。
	std::printf("[4/6] (skip FBX triangulate; fan-triangulate at build time)\n");

	std::printf("[5/6] traverse + build MeshDescriptor\n");
	zen::MeshDescriptor mesh{};
	const zen::FbxMeshImportOptions options{};
	TraverseNode(scene->GetRootNode(), mesh, options);
	std::printf("    traverse+build: %.0f ms\n", stageMs());

	std::printf("[ok] points=%zu polygons=%zu faceVertices=%zu\n",
		mesh.GetPointCount(), mesh.GetPolygonCount(), mesh.GetFaceVertexCount());

	// 描画用メッシュへ変換し、.znasset(meta=Payload, 頂点/index=Bulk)へ書き出す。
	std::printf("[6/6] build render mesh + write\n");
	const zen::RenderMeshData renderMesh{ zen::BuildRenderMesh(mesh) };
	std::printf("    build render mesh (weld): %.0f ms\n", stageMs());
	std::printf("[ok] renderVertices=%zu indices=%zu subMeshes=%zu\n",
		renderMesh.vertices.size(), renderMesh.indices.size(), renderMesh.subMeshes.size());

	int result{ 0 };
	if (argc >= 3)
	{
		const char8_t* outPath{ reinterpret_cast<const char8_t*>(argv[2]) };
		if (zen::WriteMeshAssetFile(outPath, zen::Guid::Generate(), renderMesh))
		{
			std::printf("    write znasset: %.0f ms\n", stageMs());
			std::printf("[ok] wrote %s\n", argv[2]);
		}
		else
		{
			std::printf("[error] failed to write %s\n", argv[2]);
			result = 3;
		}
	}

	manager->Destroy();
	return result;
}
