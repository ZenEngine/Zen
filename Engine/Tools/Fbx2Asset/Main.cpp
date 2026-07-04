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
#include <unordered_set>
#include <vector>

// 各 EXE/DLL は global new/delete を zen::Memory(単一共有ヒープ)へ流す規約。
// これが無いと DLL 側で確保した STL を本 exe の既定CRTヒープで解放し、ヒープ不一致クラッシュになる。
ZEN_IMPLEMENT_MODULE_MEMORY_OVERRIDES()

namespace
{
	// メッシュを持つノードを収集する(Unity/UE と同じく「ノード=メッシュアセットの単位」)。
	void CollectMeshNodes(fbxsdk::FbxNode* node, std::vector<fbxsdk::FbxNode*>& outNodes)
	{
		if (node == nullptr)
		{
			return;
		}
		if (node->GetMesh() != nullptr)
		{
			outNodes.push_back(node);
		}
		for (int childIndex = 0; childIndex < node->GetChildCount(); ++childIndex)
		{
			CollectMeshNodes(node->GetChild(childIndex), outNodes);
		}
	}

	// geometric offset(ピボット補正)。メッシュ自身の空間の一部なので頂点へ焼く(Unity/UE と同じ)。
	// **ノードの transform(親子/配置)は焼かない**: メッシュ資産はローカル空間で再利用可能にし、
	// シーン内の位置はエンティティ配置(将来の Import Into Level)が持つ。
	[[nodiscard]] fbxsdk::FbxAMatrix EvaluateGeometricOffset(fbxsdk::FbxNode* node)
	{
		return fbxsdk::FbxAMatrix{
			node->GetGeometricTranslation(fbxsdk::FbxNode::eSourcePivot),
			node->GetGeometricRotation(fbxsdk::FbxNode::eSourcePivot),
			node->GetGeometricScaling(fbxsdk::FbxNode::eSourcePivot) };
	}

	// 統合(互換)モード用: 全ノードを1メッシュへ合流させるため、global transform まで焼いて整合させる。
	[[nodiscard]] fbxsdk::FbxAMatrix EvaluateCombineBakeTransform(fbxsdk::FbxNode* node)
	{
		return node->EvaluateGlobalTransform() * EvaluateGeometricOffset(node);
	}

	// ノード名 → ファイル名(不正文字を '_' へ。空なら mesh_<idx>)。
	[[nodiscard]] std::string SanitizeName(const char* name, size_t fallbackIndex)
	{
		std::string result{ name != nullptr ? name : "" };
		for (char& c : result)
		{
			if (c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>'
				|| c == '|' || static_cast<unsigned char>(c) < 0x20)
			{
				c = '_';
			}
		}
		if (result.empty())
		{
			result = "mesh_" + std::to_string(fallbackIndex);
		}
		return result;
	}
}

int main(int argc, char** argv)
{
	if (argc < 2)
	{
		std::printf("usage: Fbx2Asset <input.fbx> <outputDir>      (メッシュノードごとに <node>.znasset を出力)\n");
		std::printf("       Fbx2Asset <input.fbx> <output.znasset> (互換: 全ノードを1メッシュへ統合)\n");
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

	std::printf("[5/6] collect mesh nodes\n");
	std::vector<fbxsdk::FbxNode*> meshNodes{};
	CollectMeshNodes(scene->GetRootNode(), meshNodes);
	std::printf("    mesh nodes: %zu\n", meshNodes.size());

	const zen::FbxMeshImportOptions options{};
	int result{ 0 };

	// 互換モード: 出力が .znasset なら従来どおり全ノードを1メッシュへ統合して書く(selftest/手動用)。
	const bool combineToSingle{ argc >= 3 && std::strlen(argv[2]) > 8
		&& std::strcmp(argv[2] + std::strlen(argv[2]) - 8, ".znasset") == 0 };

	std::printf("[6/6] build render mesh + write (%s)\n", combineToSingle ? "combine" : "per-node");
	if (combineToSingle)
	{
		zen::MeshDescriptor mesh{};
		for (fbxsdk::FbxNode* node : meshNodes)
		{
			const fbxsdk::FbxAMatrix bake{ EvaluateCombineBakeTransform(node) };
			zen::AppendFbxMeshToMeshDescriptor(*node->GetMesh(), mesh, options, &bake);
		}
		std::printf("    traverse+build: %.0f ms\n", stageMs());
		const zen::RenderMeshData renderMesh{ zen::BuildRenderMesh(mesh) };
		std::printf("[ok] renderVertices=%zu indices=%zu subMeshes=%zu\n",
			renderMesh.vertices.size(), renderMesh.indices.size(), renderMesh.subMeshes.size());
		const char8_t* outPath{ reinterpret_cast<const char8_t*>(argv[2]) };
		if (zen::WriteMeshAssetFile(outPath, zen::Guid::Generate(), renderMesh))
		{
			std::printf("[wrote] %s\n", argv[2]);
		}
		else
		{
			std::printf("[error] failed to write %s\n", argv[2]);
			result = 3;
		}
	}
	else if (argc >= 3)
	{
		// ノード分割(既定): Unity/UE と同じく「FBX ノード = メッシュアセット」。頂点は**ノードローカル空間**
		// (geometric offset のみ焼く)。シーン内の配置(node transform)はメッシュ資産に混ぜない=再利用可能。
		// 名前はノード名(重複は _N)。
		const std::string outDir{ argv[2] };
		std::unordered_set<std::string> usedNames{};
		size_t written{ 0 };
		for (size_t nodeIndex = 0; nodeIndex < meshNodes.size(); ++nodeIndex)
		{
			fbxsdk::FbxNode* node{ meshNodes[nodeIndex] };
			zen::MeshDescriptor mesh{};
			const fbxsdk::FbxAMatrix bake{ EvaluateGeometricOffset(node) };

			// 診断: 配置(node transform)を持つノードは、ローカル空間資産を原点に置いても元の位置に出ない
			// (=Import Into Level が要る)。負スケールは巻き順反転で背面カリングに消える可能性。
			{
				const fbxsdk::FbxAMatrix global{ node->EvaluateGlobalTransform() };
				const fbxsdk::FbxVector4 t4{ global.GetT() };
				const fbxsdk::FbxVector4 s4{ global.GetS() };
				const fbxsdk::FbxVector4 r4{ global.GetR() };
				const bool hasT{ t4.Length() > 1e-4 };
				const bool hasR{ r4.Length() > 1e-4 };
				const bool hasS{ (s4 - fbxsdk::FbxVector4(1, 1, 1)).Length() > 1e-4 };
				const bool negDet{ (s4[0] * s4[1] * s4[2]) < 0.0 };
				const fbxsdk::FbxVector4 geoT{ EvaluateGeometricOffset(node).GetT() };
				const bool hasGeo{ geoT.Length() > 1e-4 };
				if (hasT || hasR || hasS || negDet || hasGeo)
				{
					std::printf("[xform] %s T=(%.2f,%.2f,%.2f) R=(%.1f,%.1f,%.1f) S=(%.2f,%.2f,%.2f)%s%s\n",
						node->GetName(), t4[0], t4[1], t4[2], r4[0], r4[1], r4[2], s4[0], s4[1], s4[2],
						negDet ? " NEG-DET" : "", hasGeo ? " GEO" : "");
				}
			}
			if (zen::AppendFbxMeshToMeshDescriptor(*node->GetMesh(), mesh, options, &bake)
				!= zen::FbxMeshImportResult::Succeeded)
			{
				std::printf("[warn] skip node '%s' (empty/invalid mesh)\n", node->GetName());
				continue;
			}
			const zen::RenderMeshData renderMesh{ zen::BuildRenderMesh(mesh) };
			if (renderMesh.vertices.empty() || renderMesh.indices.empty())
			{
				std::printf("[warn] skip node '%s' (no renderable geometry)\n", node->GetName());
				continue;
			}

			std::string name{ SanitizeName(node->GetName(), nodeIndex) };
			if (!usedNames.insert(name).second)
			{
				size_t suffix{ 1 };
				std::string candidate;
				do { candidate = name + "_" + std::to_string(suffix++); } while (!usedNames.insert(candidate).second);
				name = std::move(candidate);
			}
			const std::string outPath{ outDir + "/" + name + ".znasset" };
			if (zen::WriteMeshAssetFile(reinterpret_cast<const char8_t*>(outPath.c_str()),
				zen::Guid::Generate(), renderMesh))
			{
				std::printf("[wrote] %s (vertices=%zu subMeshes=%zu)\n",
					outPath.c_str(), renderMesh.vertices.size(), renderMesh.subMeshes.size());
				++written;
			}
			else
			{
				std::printf("[error] failed to write %s\n", outPath.c_str());
				result = 3;
			}
		}
		std::printf("[ok] wrote %zu/%zu mesh assets in %.0f ms\n", written, meshNodes.size(), stageMs());
		if (written == 0 && result == 0)
		{
			result = 3; // 1つも書けなかったら失敗扱い(空 FBX 等)
		}
	}

	manager->Destroy();
	return result;
}
