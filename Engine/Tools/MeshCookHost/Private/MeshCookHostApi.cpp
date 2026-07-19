// MeshCook を C ABI で公開する cooker DLL。エディタ(StaticMeshCooker.cs)が P/Invoke する。
#include <ZnMeshCook/RenderMesh.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnAsset/AssetFile.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Memory/Memory.h>

#include <optional>

// 各 EXE/DLL で1回必須(new/delete を zen::Memory 単一共有ヒープへ流す)。
// 無いと Asset.dll が確保した STL を本 DLL の既定CRTヒープで解放しヒープ不一致クラッシュ。
ZEN_IMPLEMENT_MODULE_MEMORY_OVERRIDES()

extern "C"
{
	// StaticMesh の .znasset を読み、クック済みランタイム .znasset を outputPath へ書く。
	// 戻り値: 0=成功 / 1=引数不正 / 2=入力読込失敗 / 3=空メッシュ / 4=書込失敗。
	// クック = 検証+正規化+メッシュレット/LOD 生成(schema v2)。本 DLL の再ビルドは
	// CacheStamp(ツールバイナリ内容ハッシュ)経由で全対象の自動再クックを引き起こす。
	__declspec(dllexport) int ZenCookStaticMesh(const char* inputPath, const char* outputPath)
	{
		if (inputPath == nullptr || outputPath == nullptr)
		{
			return 1;
		}
		const char8_t* in8{ reinterpret_cast<const char8_t*>(inputPath) };
		const char8_t* out8{ reinterpret_cast<const char8_t*>(outputPath) };

		zen::RenderMeshData mesh{};
		if (!zen::ReadMeshAssetFile(in8, mesh))
		{
			return 2;
		}
		if (mesh.vertices.empty() || mesh.indices.empty())
		{
			return 3;
		}

		// GPU 駆動描画(meshlet DrawIndirect)用のメッシュレット+LOD チェーンを焼き込む。
		zen::BuildMeshlets(mesh);

		// アセット identity(GUID)は import 時に確定済み。維持する(取得不可なら新規採番)。
		zen::Guid guid{ zen::Guid::Generate() };
		if (const std::optional<zen::AssetFileHeader> header{ zen::ReadAssetFileHeader(in8) })
		{
			guid = header->assetGuid;
		}

		if (!zen::WriteMeshAssetFile(out8, guid, mesh))
		{
			return 4;
		}
		return 0;
	}

	// SkinnedMesh 版(SkinnedMeshCooker.cs が P/Invoke)。戻り値規約は ZenCookStaticMesh と同じ。
	// ウェイト/SkinBinding は import 済みなので、cook = メッシュレット/LOD 生成のみ
	// (ウェイトは vertices 並列で meshlet 化により再配置されない)。
	__declspec(dllexport) int ZenCookSkinnedMesh(const char* inputPath, const char* outputPath)
	{
		if (inputPath == nullptr || outputPath == nullptr)
		{
			return 1;
		}
		const char8_t* in8{ reinterpret_cast<const char8_t*>(inputPath) };
		const char8_t* out8{ reinterpret_cast<const char8_t*>(outputPath) };

		zen::SkinnedRenderMeshData mesh{};
		if (!zen::ReadSkinnedMeshAssetFile(in8, mesh))
		{
			return 2;
		}
		if (mesh.base.vertices.empty() || mesh.base.indices.empty())
		{
			return 3;
		}

		zen::BuildMeshlets(mesh.base);

		zen::Guid guid{ zen::Guid::Generate() };
		if (const std::optional<zen::AssetFileHeader> header{ zen::ReadAssetFileHeader(in8) })
		{
			guid = header->assetGuid;
		}

		if (!zen::WriteSkinnedMeshAssetFile(out8, guid, mesh))
		{
			return 4;
		}
		return 0;
	}
}
