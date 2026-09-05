#pragma once
#include <cstdint>

namespace zen
{
	/**
	* wire アセット型 ID(.znasset ヘッダ assetTypeId)の**単一真実**。
	* Res*::kTypeId(Engine)と cooker(MeshCook/TextureCook の native writer・C# は [AssetType] ミラー)の
	* 両方がここを参照する(旧: Res* と cook モジュールに同値が二重定義され 3 箇所同期の手作業だった)。
	* 値は on-disk LE バイト列が ASCII 4 文字になるよう選ぶ(コメントの "XXXX" 表記=ファイル上のバイト列)。
	*/
	inline constexpr uint32_t kTexture2DAssetTypeId{ 0x32584554u };   // on-disk LE bytes "TEX2"
	inline constexpr uint32_t kTextureCubeAssetTypeId{ 0x43584554u }; // on-disk LE bytes "TEXC"
	inline constexpr uint32_t kStaticMeshAssetTypeId{ 0x4853544Du };  // on-disk LE bytes "MTSH"
	inline constexpr uint32_t kSkinnedMeshAssetTypeId{ 0x4E4B534Du }; // on-disk LE bytes "MSKN"
	inline constexpr uint32_t kSkeletonAssetTypeId{ 0x4C454B53u };    // on-disk LE bytes "SKEL"
	inline constexpr uint32_t kAnimClipAssetTypeId{ 0x4D494E41u };    // on-disk LE bytes "ANIM"
	inline constexpr uint32_t kMaterialAssetTypeId{ 0x4D41544Cu };    // on-disk LE bytes "LTAM"('MATL' の u32)
	// マテリアルインスタンス。**ソース側だけの型**で、ランタイムがこの ID を読むことはない —
	// cook 産物は親と同じ 'MATL'(自己完結: 親の DXIL を同梱し sourceHash も親と同一なので PSO は共有される)。
	// ここに置くのは ID の重複予約を防ぐため(型 ID の単一真実)。
	inline constexpr uint32_t kMaterialInstanceAssetTypeId{ 0x4D415449u }; // on-disk LE bytes "ITAM"('MATI' の u32)
	inline constexpr uint32_t kPrefabAssetTypeId{ 0x50524642u };      // on-disk LE bytes "BFRP"('PRFB' の u32)
	// レベル。C# の LevelAsset は [AssetType] 明示なし = AssetTypeKey.Of の既定(型名 "LevelAsset" の FNV-1a 32bit)。
	// 既存レベルの .znasset ヘッダがこの値なので、C# 側に明示属性を付けるときも必ずこの値にすること(単一真実)。
	inline constexpr uint32_t kLevelAssetTypeId{ 0x58A17943u };
	inline constexpr uint32_t kUiLayoutAssetTypeId{ 0x55494C59u };    // on-disk LE bytes "YLIU"('UILY' の u32)
	inline constexpr uint32_t kTerrainAssetTypeId{ 0x4E525254u };     // on-disk LE bytes "TRRN"
	// シーケンス(カットシーン)。ソース=C# SequenceAsset(ZTFS)、cooked=SequenceProduct(ZPRB。CutsceneModel.md の 'SEQP')。
	// ソースと product は同じ型 ID(Prefab/Level と同じ流儀: 封筒の IsProduct で区別)。
	inline constexpr uint32_t kSequenceAssetTypeId{ 0x4E514553u };    // on-disk LE bytes "SEQN"
	// データテーブル(UE DataTable 相当)。ソース=C# DataTableAsset(ZTFS)。cook / ランタイム消費は未実装(ID の予約のみ)。
	inline constexpr uint32_t kDataTableAssetTypeId{ 0x4C425444u };   // on-disk LE bytes "DTBL"
}
