// MeshCook を C ABI で公開する cooker DLL。エディタ(StaticMeshCooker.cs)が P/Invoke する。
#include <ZnMeshCook/ImportedMeshGeometry.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnAsset/AssetFile.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Memory/Memory.h>

#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>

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
	// hullPoints/hullPointCounts = simple コリジョン凸包(C# StaticMeshAsset.CollisionHulls が真実。
	// エディタの明示生成で作られた点群をここでは product へ**詰め替えるだけ**。生成はしない)。
	// hullPoints = float3 × hullPointTotal(ハル順連結)、hullPointCounts = ハルごとの点数 × hullCount。
	// hullIndices = 三角形リスト(ハル順連結・ハルローカル index。可視化用)、hullIndexCounts = ハルごとの個数。
	// useImportedTangents: 0(既定)= MikkTSpace 接線を cook がここで再計算(派生データの真実は cook 側。
	// ツール更新の再 cook だけで全メッシュへ反映)/ 1 = ZMGI に焼かれたオーサリング済み接線を採用。
	// meshletFlags: bit0 = kMeshletFlagAggregateGeometry(植生 = 葉群の面積保存 LOD。Foliage.md M5)。
	// 戻り値: 0=成功 / 1=引数不正 / 2=入力読込失敗 / 3=空メッシュ / 4=書込失敗 / 6=slotMap 範囲外。
	// クック = 検証+slot remap+メッシュレット/LOD 生成。本 DLL の再ビルドは
	// CacheStamp(ツールバイナリ内容ハッシュ)経由で全対象の自動再クックを引き起こす。
	__declspec(dllexport) int ZenCookStaticMesh(
		const char* inputPath, const char* outputPath,
		const uint8_t* materialGuids, int materialCount,
		const uint32_t* slotMap, int slotMapCount,
		const float* hullPoints, const uint32_t* hullPointCounts,
		const uint32_t* hullIndices, const uint32_t* hullIndexCounts, int hullCount,
		uint32_t collisionFlags,
		int32_t useImportedTangents,
		uint32_t meshletFlags)
	{
		if (inputPath == nullptr || outputPath == nullptr
			|| (materialCount > 0 && materialGuids == nullptr)
			|| (slotMapCount > 0 && slotMap == nullptr)
			|| (hullCount > 0 && (hullPoints == nullptr || hullPointCounts == nullptr))
			|| materialCount < 0 || slotMapCount < 0 || hullCount < 0)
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
		// タンジェントの真実は cook 側(既定): 派生データなので MikkTSpace で毎回作り直す。
		// アルゴリズム/フォーマット変更は本 DLL のツールスタンプ経由の再 cook だけで全メッシュへ
		// 自動反映される(ZMGI 再 import 不要)。useImportedTangents=1 は ZMGI に焼かれた
		// オーサリング済み値をそのまま採用する明示オプション。
		if (useImportedTangents == 0)
		{
			zen::RecomputeTangentsMikkTSpace(mesh);
		}
		mesh.defaultMaterials = DecodeGuids(materialGuids, materialCount);
		mesh.collisionFlags = collisionFlags;

		// simple コリジョン凸包の詰め替え(点/インデックスの範囲テーブル + 連結列へ変換)。
		{
			uint32_t pointOffset{ 0 };
			uint32_t indexOffset{ 0 };
			for (int h = 0; h < hullCount; ++h)
			{
				// index は両配列が揃っているときだけ読む(旧形式=index 無しの互換。C# 側もガード済みだが
				// P/Invoke 境界は防御的に=片側 null で hullIndexCounts[h] を読むと配列外読みで落ちる)。
				const uint32_t indexCount{
					(hullIndices != nullptr && hullIndexCounts != nullptr) ? hullIndexCounts[h] : 0 };
				mesh.collisionHulls.push_back(
					zen::CollisionHullRange{ pointOffset, hullPointCounts[h], indexOffset, indexCount });
				for (uint32_t p = 0; p < hullPointCounts[h]; ++p)
				{
					const float* xyz{ hullPoints + (static_cast<size_t>(pointOffset) + p) * 3 };
					mesh.collisionHullPoints.push_back(zen::CollisionHullPoint{ xyz[0], xyz[1], xyz[2] });
				}
				for (uint32_t i = 0; i < indexCount; ++i)
				{
					mesh.collisionHullIndices.push_back(hullIndices[indexOffset + i]);
				}
				pointOffset += hullPointCounts[h];
				indexOffset += indexCount;
			}
		}

		// complex コリジョン(Use Complex As Simple)は専用トライメッシュ(位置 weld 済み)を焼き込む。
		// ランタイムはこちらを読む=レンダー頂点 CPU は GPU 化後に evict できる。
		if ((collisionFlags & zen::kCollisionFlagUseComplexAsSimple) != 0)
		{
			zen::BuildComplexCollision(mesh);
		}

		// GPU 駆動描画(meshlet DrawIndirect)用のメッシュレット+LOD チェーンを焼き込む(remap 後)。
		zen::BuildMeshlets(mesh, zen::MeshletBuildOptions{ .aggregateGeometry = (meshletFlags & 0x1u) != 0 });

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

		// 離散 LOD(bulk[1..] = GeometryLod1..。SkinnedMeshLod.md)。LOD も同じ remap+meshlet 生成を通す
		// (slot は LOD0 と同じ imported 空間で焼かれている=同一 slotMap が正)。
		std::vector<zen::SkinnedRenderMeshData> lods{};
		if (!zen::ReadImportedSkinnedMeshGeometryLodsFromAsset(in8, lods))
		{
			return 2;
		}
		for (zen::SkinnedRenderMeshData& lod : lods)
		{
			if (lod.base.vertices.empty() || lod.base.indices.empty())
			{
				return 3;
			}
			if (!RemapMaterialSlots(lod.base, slotMap, slotMapCount))
			{
				return 6;
			}
			zen::BuildMeshlets(lod.base);
		}

		zen::Guid guid{ zen::Guid::Generate() };
		if (const std::optional<zen::AssetFileHeader> header{ zen::ReadAssetFileHeader(in8) })
		{
			guid = header->assetGuid;
		}

		if (!zen::WriteSkinnedMeshAssetFile(out8, guid, mesh,
			zen::Span<const zen::SkinnedRenderMeshData>{ lods.data(), lods.size() }))
		{
			return 4;
		}
		return 0;
	}
}
