// MeshCook を C ABI で公開する cooker DLL。エディタ(StaticMeshCooker.cs)が P/Invoke する。
#include <ZnMeshCook/ImportedAnimation.h>
#include <ZnMeshCook/ImportedMeshGeometry.h>
#include <ZnMeshCook/MeshReduction.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/AssetTypeNames.h> // AssetTypeIds(正典型名から導出)
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Hal/PlatformMisc.h>
#include <ZnCore/Modules/ModuleManager.h>

#include <cstdint>
#include <cmath>
#include <string>
#include <cstdio>
#include <cstring>
#include <optional>
#include <vector>

// ツール DLL のモジュール宣言(DLL 時のメモリオーバーライド + 静的リンクアンカー。1 バイナリ 1 回。詳細は ModuleManager.h)。
ZEN_IMPLEMENT_MODULE(zen::DefaultModuleImpl, MeshCookHost)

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
			if (subMesh.materialSlot > zen::kMeshletMaxMaterialSlot)
			{
				// 0xFF00.. はクラスタの多材質の印(MeshletMultiMaterialClusters.md F1)。黙って飽和させず cook を失敗にする。
				zen::PlatformMisc::WriteToStdErr(u8"[MeshCookHost] materialSlot が上限(0xFEFF)を超える\n");
				return false;
			}
		}
		// クラスタの範囲表と counts に materialSlot を焼くため、remap は BuildMeshlets **より前**に行うこと(呼び出し側の順序契約)。
		return true;
	}

	// cook のメッシュレット設定(StaticMesh / SkinnedMesh の全メッシュ共通。集合体かどうかだけ呼び出しごと)。
	// **cook の既定 = RenderMesh.h の MeshletBuildOptions の構造体の既定**(既定値の出どころは構造体の 1 か所。2026-10-13 の V3 =
	// MeshletBoundaryPricing.md §9.7: 不連続線のずれを段の誤差の下限に入れない・属性の重みに辺長の係数を掛けない・重み 法線 0.5 / UV0 0.25 /
	// 色 0.5 / UV1 0.25・ErrorClamped なし。V3 にしたとき旧 cook の T 1 と同じ画質になる主ビューの T は 0.8 だった。主ビューの T の既定は
	// r.VisBuffer.LodPixelError = 2026-11-04 から UE の既定に合わせた 1.0。PipelineCommon.cpp・MeshletCookQuality.md §85)。
	// **cook の変種の実験はここに上書きを書く**(MeshletCookQuality.md §13.3・MeshletBoundaryPricing.md §9。例 `.discontinuityBound = ...`):
	// MeshCookHost_Win64.vcxproj を Profile で再ビルドすれば、cook ツールのソース閉包スタンプが変わり、次の cook で全メッシュが cook し直しになる。
	// 既定そのものを変えるなら構造体の既定を変える(エディタのプレビュー・植生のランタイム生成・テストも同じ既定になる)。
	// constexpr にしない(MeshletBuildOptions は std::string の欄 = levelOverrideFile を持つ)。
	const zen::MeshletBuildOptions kCookMeshletOptions{};

	// cook の変種(実験用。zen.exe の `--meshlet-variant <印>` → ZenSetMeshletCookVariant。既定 = 空 = 構造体の既定)。
	// 印の解釈は ApplyMeshletBuildVariant(MeshletCookQuality.md §51.12)。C# 側は印を cook のキー(CacheStamp)に足すので、
	// 変種ごとに別の product として焼き直される(派生キャッシュが別の変種の成果物を返さない)。
	std::string gMeshletCookVariant{};

	// 資産の設定(MeshReductionSettings。Docs/Design/MeshReduction.md)→ cook の内部設定。入口は MakeMeshletBuildOptions の 1 つ。
	// 変種(計測用の印)はその結果に後から掛ける上書き(LK<r> で残す割合も上書きできる)。
	[[nodiscard]] zen::MeshletBuildOptions CookMeshletOptions(const zen::MeshReductionSettings& settings)
	{
		zen::MeshletBuildOptions options{ zen::MakeMeshletBuildOptions(settings) };
		if (!gMeshletCookVariant.empty() && !zen::ApplyMeshletBuildVariant(options, gMeshletCookVariant))
		{
			// ZenSetMeshletCookVariant で検証済みなので来ない。来たら既定で焼かず止める(黙って既定にしない)。
			zen::PlatformMisc::WriteToStdErr(u8"MeshCookHost: invalid meshlet variant\n");
			std::abort();
		}
		return options;
	}
}

extern "C"
{
	// cook の変種(実験用)をプロセス全体に設定する。utf8 = '+' 区切りの印(空 / null = 既定)。戻り 0 = 受理、1 = 知らない印(設定は変えない)。
	// 以後の ZenCookStaticMesh / ZenCookSkinnedMesh のメッシュレット構築に効く(集合体は aggregateGeometry のまま)。MeshletCookQuality.md §51.12。
	__declspec(dllexport) int32_t ZenSetMeshletCookVariant(const char* utf8)
	{
		const std::string text{ utf8 != nullptr ? utf8 : "" };
		zen::MeshletBuildOptions probe{ kCookMeshletOptions };
		if (!zen::ApplyMeshletBuildVariant(probe, text))
		{
			return 1;
		}
		gMeshletCookVariant = text;
		return 0;
	}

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
	// lod0KeepRatio: LOD0 に残す元の三角形の割合(C# StaticMeshAsset.Lod0KeepRatio。1 = 全部。MeshletCookQuality.md §116.6)。集合体では無視。
	// reductionQuality: 簡約の品質の段(zen::MeshReductionQuality と同番号。C# StaticMeshAsset.ReductionQuality。MeshReduction.md)。知らない値は 1 = 引数不正。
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
		uint32_t meshletFlags,
		uint32_t collisionDefault,
		uint32_t cookFlags,
		float lod0KeepRatio,
		uint32_t reductionQuality)
	{
		if (!zen::IsValidMeshReductionQuality(reductionQuality))
		{
			return 1;
		}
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
		mesh.collisionDefault = collisionDefault; // CollisionDefaultPolicy(C# StaticMeshAsset.CollisionDefault と同番号)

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
		const bool aggregateGeometry{ (meshletFlags & 0x1u) != 0 };
		if (aggregateGeometry && !mesh.vertexAttributes.empty())
		{
			// 集合体 cook は頂点を足すので追加の頂点属性(頂点カラー / UV1)を運べない(VertexColorUv1.md §1)。黙って捨てない。
			zen::PlatformMisc::WriteToStdErr(
				u8"[MeshCookHost] 警告: 集合体 cook(aggregateGeometry)は頂点カラー / UV1 を運べないので捨てた\n");
		}
		zen::MeshReductionSettings reduction{};
		reduction.quality = static_cast<zen::MeshReductionQuality>(reductionQuality);
		reduction.keepTriangleRatio = lod0KeepRatio;
		reduction.aggregate = aggregateGeometry;
		zen::BuildMeshlets(mesh, CookMeshletOptions(reduction));

		// アセット identity(GUID)は C# import が確定済み。source envelope から維持する。
		zen::Guid guid{ zen::Guid::Generate() };
		if (const std::optional<zen::AssetFileHeader> header{ zen::ReadAssetFileHeader(in8) })
		{
			guid = header->assetGuid;
		}

		// cookFlags bit0 = 描画データを出さない(Server profile。Collision.md D3)。
		// ページ化(MeshStreaming.md §4)は条件を満たすメッシュだけ。前提が崩れたら書かずに失敗する(理由を stderr へ)。
		std::string writeError{};
		zen::MeshWriteOptions writeOptions{};
		writeOptions.stripRenderData = (cookFlags & 0x1u) != 0;
		writeOptions.outError = &writeError;
		writeOptions.packVertexStream = true; // 非ページ化の頂点を GPU に置く形で書く(MeshVertexCompression.md 段 A)
		if (!zen::WriteMeshAssetFile(out8, guid, mesh, writeOptions))
		{
			if (!writeError.empty())
			{
				const std::u8string message{ u8"[MeshCookHost] 書き出しに失敗: " + std::u8string{ writeError.begin(), writeError.end() } + u8"\n" };
				zen::PlatformMisc::WriteToStdErr(message);
			}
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

		zen::BuildSkinnedMeshlets(mesh, CookMeshletOptions(zen::MeshReductionSettings{})); // 頂点を動かす簡約は使わない(ウェイトの並列配列)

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
			zen::BuildSkinnedMeshlets(lod, CookMeshletOptions(zen::MeshReductionSettings{}));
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

	// Skeleton source(.znasset: payload=C# ZTFS・bulk[0]=ImportedSkeleton 'ZSKA')を読み、
	// クック済みランタイム .znasset(ZPRB SkeletonProduct)を outputPath へ書く。identity は source の AssetId。
	// 戻り値: 0=成功 1=引数不正 2=読取失敗(bulk 無し/ZSKA 破損) 3=joint 無し 4=書込失敗
	__declspec(dllexport) int ZenCookSkeleton(const char* inputPath, const char* outputPath)
	{
		if (inputPath == nullptr || outputPath == nullptr)
		{
			return 1;
		}
		const char8_t* in8{ reinterpret_cast<const char8_t*>(inputPath) };
		const char8_t* out8{ reinterpret_cast<const char8_t*>(outputPath) };
		zen::SkeletonData skeleton{};
		if (!zen::ReadImportedSkeletonFromAsset(in8, skeleton))
		{
			return 2;
		}
		if (skeleton.joints.empty())
		{
			return 3;
		}
		zen::Guid guid{ zen::Guid::Generate() };
		if (const std::optional<zen::AssetFileHeader> header{ zen::ReadAssetFileHeader(in8) })
		{
			guid = header->assetGuid;
		}
		return zen::WriteSkeletonAssetFile(out8, guid, skeleton) ? 0 : 4;
	}

	// AnimClip source(.znasset: payload=C# ZTFS・bulk[0]=ImportedAnimClip 'ZANA')を読み、
	// クック済みランタイム .znasset(ZPRB AnimClipProduct + 3 bulk)を outputPath へ書く。
	// extractRootMotion: 1 = root の水平移動+ヨーを rootMotion へ分離(in-place 化)/ 0 = ポーズに残す。
	// 戻り値: 0=成功 1=引数不正 2=読取失敗(bulk 無し/ZANA 破損) 3=トラック無し 4=書込失敗
	__declspec(dllexport) int ZenCookAnimClip(const char* inputPath, const char* outputPath, int extractRootMotion)
	{
		if (inputPath == nullptr || outputPath == nullptr)
		{
			return 1;
		}
		const char8_t* in8{ reinterpret_cast<const char8_t*>(inputPath) };
		const char8_t* out8{ reinterpret_cast<const char8_t*>(outputPath) };
		zen::ImportedAnimClipData imported{};
		if (!zen::ReadImportedAnimClipFromAsset(in8, imported))
		{
			return 2;
		}
		if (imported.jointPathHashes.empty() || imported.frameCount == 0)
		{
			return 3;
		}
		zen::AnimClipData cooked{};
		zen::CookAnimClip(imported, zen::AnimClipCookOptions{ .extractRootMotion = extractRootMotion != 0 }, cooked);
		zen::Guid guid{ zen::Guid::Generate() };
		if (const std::optional<zen::AssetFileHeader> header{ zen::ReadAssetFileHeader(in8) })
		{
			guid = header->assetGuid;
		}
		return zen::WriteAnimClipAssetFile(out8, guid, cooked) ? 0 : 4;
	}

	// 旧形式(product 直置きの Skeleton/AnimClip .znasset)→ authoring artifact('ZSKA' / 'ZANA' の生 blob)を
	// outputPath へ書く(移行用。C# が bulk へ包んで source 化する)。型はヘッダの assetTypeId で判定。
	// 戻り値: 0=成功 1=引数不正 2=読取失敗(product でない/破損) 3=対象外の型 4=書込失敗
	__declspec(dllexport) int ZenConvertLegacyAnimationAsset(const char* inputPath, const char* outputPath)
	{
		if (inputPath == nullptr || outputPath == nullptr)
		{
			return 1;
		}
		const char8_t* in8{ reinterpret_cast<const char8_t*>(inputPath) };
		const std::optional<zen::AssetFileHeader> header{ zen::ReadAssetFileHeader(in8) };
		if (!header)
		{
			return 2;
		}
		std::vector<std::byte> blob{};
		if (header->assetTypeId == zen::AssetTypeIds::kSkeleton)
		{
			zen::SkeletonData skeleton{};
			if (!zen::ReadSkeletonAssetFile(in8, skeleton))
			{
				return 2;
			}
			blob = zen::BuildImportedSkeleton(skeleton);
		}
		else if (header->assetTypeId == zen::AssetTypeIds::kAnimClip)
		{
			zen::AnimClipData cooked{};
			if (!zen::ReadAnimClipAssetFile(in8, cooked))
			{
				return 2;
			}
			blob = zen::BuildImportedAnimClip(zen::ImportedAnimClipFromCooked(cooked));
		}
		else
		{
			return 3;
		}
		std::FILE* file{ nullptr };
		if (fopen_s(&file, outputPath, "wb") != 0 || file == nullptr)
		{
			return 4;
		}
		const size_t written{ std::fwrite(blob.data(), 1, blob.size(), file) };
		std::fclose(file);
		return written == blob.size() ? 0 : 4;
	}
}
