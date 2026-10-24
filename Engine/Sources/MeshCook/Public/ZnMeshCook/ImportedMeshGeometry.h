#pragma once
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnCore/Containers/Span.h>
#include <cstdint>
#include <vector>

namespace zen
{
	//==================================================================
	// ImportedMeshGeometry — import 時ジオメトリの versioned バイナリ codec。
	//
	// 役割: Fbx2Asset(生成者)⇄ C# importer(最終 .znasset の所有者)間の一時輸送物、
	// および source .znasset の bulk[0](不透明 blob)としての永続形。
	// **ZPRB(runtime product)ではない** — source/product の境界を保つため、
	// ZNSTRUCT(Product)/ProductBlobBuilder は使わず、自前の magic/version/kind で自己検証する。
	// meshlet は含まない(cook 生成)。skeletonGuid も含まない(C# SkinnedMeshAsset.Skeleton が真実)。
	//
	// レイアウト(little-endian・全 POD memcpy):
	//   [magic u32 'ZMGI'][version u16 = 1][kind u16(1=static / 2=skinned)]
	//   [vertexStride u32 = sizeof(StaticMeshVertex)][vertexCount u32][indexCount u32][subMeshCount u32]
	//   [boundsMin f32x3][boundsMax f32x3]
	//   subMeshes  : StaticMeshSubMesh × subMeshCount(12B)
	//   vertices   : StaticMeshVertex × vertexCount(32B)
	//   indices    : u32 × indexCount
	//   -- kind == skinned のみ --
	//   [skinJointCount u32][weightStride u32 = sizeof(SkinWeight)]
	//   [quantBoundsMin f32x3][quantBoundsMax f32x3]
	//   weights          : SkinWeight × vertexCount(16B)
	//   jointPathHashes  : u64 × skinJointCount
	//   inverseBind      : f32 × 12 × skinJointCount
	//   jointBounds      : f32 × skinJointCount
	//   -- v3 以降(両 kind)--
	//   [attributeFlags u32][attributeStride u32 = sizeof(StaticMeshVertexAttributes)]
	//   attributes : StaticMeshVertexAttributes × vertexCount(flags == 0 なら無し。VertexColorUv1.md §2.4)
	// 読みは magic/version/kind/stride/サイズ整合を全検証(不正 = false・fail-loud)。
	//==================================================================

	inline constexpr uint32_t kImportedMeshGeometryMagic{ 0x49474D5Au };  // 'ZMGI'(LE で "ZMGI")
	// v2: StaticMeshVertex 32B → 48B(MikkTSpace tangent float4 追加)。v1 は stride 検証でも弾かれる
	// (fail-loud → 元 FBX から再 import。レイアウト変更の規約どおり)。
	// tangent 欄の意味(2026-08-23 改訂): **オーサリング/import 時の値の持ち込み**(w=0 = なし)。
	// 描画に使う接線の真実は cook 側(RecomputeTangentsMikkTSpace が既定で再計算)にあり、
	// ここに焼かれた値が採用されるのはアセット設定 UseImportedTangents=true のときだけ。
	// 以後のタンジェント関連のアルゴリズム変更は ZMGI 昇版(=全再 import)ではなく再 cook で反映する。
	// v3: 末尾に追加の頂点属性ブロック(頂点カラー / UV1。VertexColorUv1.md §2.4)。v2 は「追加属性なし」として読める
	// (既存アセットは再 import 不要。新しい属性を反映するには元ファイルから再 import する)。
	inline constexpr uint16_t kImportedMeshGeometryVersion{ 3 };
	inline constexpr uint16_t kImportedMeshGeometryMinVersion{ 2 };

	enum class ImportedMeshKind : uint16_t
	{
		Static = 1,
		Skinned = 2,
	};

	/** RenderMeshData(meshlet 以外)→ blob。 */
	[[nodiscard]] std::vector<std::byte> BuildImportedMeshGeometry(const RenderMeshData& mesh);

	/** blob → RenderMeshData(kind=Static 必須。meshlet 系は空のまま)。 */
	[[nodiscard]] bool ParseImportedMeshGeometry(Span<const std::byte> blob, RenderMeshData& outMesh);

	/**
	* source .znasset(payload = C# ZTFS。**ここでは読まない**)の bulk[0] から geometry を読む。
	* assetTypeId が AssetTypeIds::kStaticMesh であること・blob の kind が Static であることを検証する。
	*/
	[[nodiscard]] bool ReadImportedMeshGeometryFromAsset(const char8_t* path, RenderMeshData& outMesh);

	/** SkinnedRenderMeshData(meshlet/skeletonGuid 以外)→ blob。 */
	[[nodiscard]] std::vector<std::byte> BuildImportedSkinnedMeshGeometry(const SkinnedRenderMeshData& mesh);

	/** blob → SkinnedRenderMeshData(kind=Skinned 必須。skeletonGuid は触らない)。 */
	[[nodiscard]] bool ParseImportedSkinnedMeshGeometry(Span<const std::byte> blob, SkinnedRenderMeshData& outMesh);

	/** source .znasset の bulk[0] から skinned geometry を読む(typeId = AssetTypeIds::kSkinnedMesh 検証)。 */
	[[nodiscard]] bool ReadImportedSkinnedMeshGeometryFromAsset(const char8_t* path, SkinnedRenderMeshData& outMesh);

	/**
	* source .znasset の bulk[1..] から追加 LOD(LOD1..)の skinned geometry を読む
	* (SkinnedMeshLod.md。bulk 行は宣言パス ordinal 順で Geometry(LOD0)=行 0、GeometryLod1.. が続く)。
	* LOD 無し = 空で true。いずれかの blob が壊れていれば false(fail-loud)。
	*/
	[[nodiscard]] bool ReadImportedSkinnedMeshGeometryLodsFromAsset(
		const char8_t* path, std::vector<SkinnedRenderMeshData>& outLods);
}
