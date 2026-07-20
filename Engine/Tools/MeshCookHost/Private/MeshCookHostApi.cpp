// MeshCook を C ABI で公開する cooker DLL。エディタ(StaticMeshCooker.cs)が P/Invoke する。
#include <ZnMeshCook/ImportedMeshGeometry.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnAsset/AssetFile.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Memory/Memory.h>

#include <cstring>
#include <optional>

// 各 EXE/DLL で1回必須(new/delete を zen::Memory 単一共有ヒープへ流す)。
// 無いと Asset.dll が確保した STL を本 DLL の既定CRTヒープで解放しヒープ不一致クラッシュ。
ZEN_IMPLEMENT_MODULE_MEMORY_OVERRIDES()

namespace
{
	// 16B×n(low u64, high u64 LE)→ Guid 配列。C# 側 GuidBytes ヘルパとバイト順契約を共有する。
	std::vector<zen::Guid> DecodeGuids(const uint8_t* bytes, int count)
	{
		std::vector<zen::Guid> guids{};
		guids.resize(static_cast<size_t>(count));
		if (count > 0)
		{
			std::memcpy(guids.data(), bytes, static_cast<size_t>(count) * sizeof(zen::Guid));
		}
		return guids;
	}

	// submesh.materialSlot(imported 順)→ 永続 Materials index へ変換。範囲外 = 契約違反(false)。
	bool RemapMaterialSlots(zen::RenderMeshData& mesh, const uint32_t* slotMap, int slotMapCount)
	{
		for (zen::StaticMeshSubMesh& subMesh : mesh.subMeshes)
		{
			if (subMesh.materialSlot >= static_cast<uint32_t>(slotMapCount))
			{
				return false;
			}
			subMesh.materialSlot = slotMap[subMesh.materialSlot];
		}
		// meshlet はサブメッシュ単位で生成され counts に materialSlot を焼くため、
		// remap は BuildMeshlets **より前**に行うこと(呼び出し側の順序契約)。
		return true;
	}
}

extern "C"
{
	// StaticMesh source(.znasset: payload=C# ZTFS・bulk[0]=ImportedMeshGeometry)を読み、
	// クック済みランタイム .znasset(ZPRB MeshProduct + defaultMaterials + 6 bulk)を outputPath へ書く。
	// materialGuids = 16B×materialCount(low u64, high u64 LE)。**永続 Materials 順**。
	// slotMap = imported slot index → 永続 Materials index(u32×slotMapCount)。
	// 戻り値: 0=成功 / 1=引数不正 / 2=入力読込失敗 / 3=空メッシュ / 4=書込失敗 / 6=slotMap 範囲外。
	// クック = 検証+slot remap+メッシュレット/LOD 生成。本 DLL の再ビルドは
	// CacheStamp(ツールバイナリ内容ハッシュ)経由で全対象の自動再クックを引き起こす。
	__declspec(dllexport) int ZenCookStaticMesh(
		const char* inputPath, const char* outputPath,
		const uint8_t* materialGuids, int materialCount,
		const uint32_t* slotMap, int slotMapCount)
	{
		if (inputPath == nullptr || outputPath == nullptr
			|| (materialCount > 0 && materialGuids == nullptr)
			|| (slotMapCount > 0 && slotMap == nullptr)
			|| materialCount < 0 || slotMapCount < 0)
		{
			return 1;
		}
		const char8_t* in8{ reinterpret_cast<const char8_t*>(inputPath) };
		const char8_t* out8{ reinterpret_cast<const char8_t*>(outputPath) };

		zen::RenderMeshData mesh{};
		if (!zen::ReadImportedMeshGeometryFromAsset(in8, mesh))
		{
			return 2;
		}
		if (mesh.vertices.empty() || mesh.indices.empty())
		{
			return 3;
		}
		if (!RemapMaterialSlots(mesh, slotMap, slotMapCount))
		{
			return 6;
		}
		mesh.defaultMaterials = DecodeGuids(materialGuids, materialCount);

		// GPU 駆動描画(meshlet DrawIndirect)用のメッシュレット+LOD チェーンを焼き込む(remap 後)。
		zen::BuildMeshlets(mesh);

		// アセット identity(GUID)は C# import が確定済み。source envelope から維持する。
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

	// SkinnedMesh 版(SkinnedMeshCooker.cs が P/Invoke)。戻り値規約は ZenCookStaticMesh と同じ
	// (+5 = skeletonGuid 不正)。ウェイト/SkinBinding は import 済みなので cook = remap+メッシュレット生成のみ
	// (ウェイトは vertices 並列で meshlet 化により再配置されない)。
	// skeletonGuid = 16B 必須(C# SkinnedMeshAsset.Skeleton が真実。product へここで焼く)。
	__declspec(dllexport) int ZenCookSkinnedMesh(
		const char* inputPath, const char* outputPath,
		const uint8_t* materialGuids, int materialCount,
		const uint32_t* slotMap, int slotMapCount,
		const uint8_t* skeletonGuid)
	{
		if (inputPath == nullptr || outputPath == nullptr
			|| (materialCount > 0 && materialGuids == nullptr)
			|| (slotMapCount > 0 && slotMap == nullptr)
			|| materialCount < 0 || slotMapCount < 0)
		{
			return 1;
		}
		zen::Guid skeleton{};
		if (skeletonGuid == nullptr)
		{
			return 5;
		}
		std::memcpy(&skeleton, skeletonGuid, sizeof(zen::Guid));
		if (!skeleton.IsValid())
		{
			return 5;
		}
		const char8_t* in8{ reinterpret_cast<const char8_t*>(inputPath) };
		const char8_t* out8{ reinterpret_cast<const char8_t*>(outputPath) };

		zen::SkinnedRenderMeshData mesh{};
		if (!zen::ReadImportedSkinnedMeshGeometryFromAsset(in8, mesh))
		{
			return 2;
		}
		if (mesh.base.vertices.empty() || mesh.base.indices.empty())
		{
			return 3;
		}
		if (!RemapMaterialSlots(mesh.base, slotMap, slotMapCount))
		{
			return 6;
		}
		mesh.base.defaultMaterials = DecodeGuids(materialGuids, materialCount);
		mesh.skeletonGuid = skeleton;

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
