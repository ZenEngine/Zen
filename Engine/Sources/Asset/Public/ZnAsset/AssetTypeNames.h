#pragma once
#include <ZnCore/Misc/AssetTypeId.h> // AssetTypeId / HashAssetTypeName

namespace zen
{
	/**
	* **エンジン組み込み型**の正典型名。native cooker(MeshCook/TextureCook/TerrainCook 等)と
	* ランタイム(`Res*`)は別モジュールで、共通の土台は Asset モジュールしかないため、
	* 「native cooker が焼いて native ランタイムが読む」型**だけ**がここで名前を共有する
	* (C# が焼く型は C++/C# が同じリテラルを各自書く — 共有ヘッダは要らない)。
	*
	* **プラグインはここに追記しない**。プラグインのアセット型は自分の `Res*` に `ZN_ASSET_TYPE`、
	* C# 側に `[AssetType("...")]` を書くだけでよい(型 ID の名前空間は中央管理されていない —
	* 衝突は HeaderTool が全宣言を集めて検出する)。
	*
	* 名前は `"Zen.<型>"`。**リネームは wire 互換を壊す**(= 全アセット resave が要る)ので、
	* C++ のクラス名を変えても**ここは追従させない**。
	*/
	namespace AssetTypeNames
	{
		inline constexpr const char8_t* kTexture2D{ u8"Zen.Texture2D" };
		inline constexpr const char8_t* kTextureCube{ u8"Zen.TextureCube" };
		inline constexpr const char8_t* kStaticMesh{ u8"Zen.StaticMesh" };
		inline constexpr const char8_t* kSkinnedMesh{ u8"Zen.SkinnedMesh" };
		inline constexpr const char8_t* kSkeleton{ u8"Zen.Skeleton" };
		inline constexpr const char8_t* kAnimClip{ u8"Zen.AnimClip" };
		inline constexpr const char8_t* kTerrain{ u8"Zen.Terrain" };
		inline constexpr const char8_t* kPlacedInstances{ u8"Zen.PlacedInstances" };

		/**
		* ソース専用型(`Res*` を持たない)のうち、**C++ が ID を必要とする**もの。
		* MaterialInstance は cook 産物が親と同じ 'Zen.Material' になる(自己完結)ので
		* ランタイムは読まないが、エディタのサムネイル/プレビューがソース封筒の型で分岐する。
		*/
		inline constexpr const char8_t* kMaterialInstance{ u8"Zen.MaterialInstance" };
	}

	/**
	* 上の正典型名から**導出**した wire 型 ID。手書きの数値はどこにも無い(名前が単一真実)。
	* `Res*` を持つ型は `ResXxx::kTypeId` でも同じ値が引けるので、Engine に依存できる層は
	* そちらを使ってよい。ここは Engine に依存できない cook モジュール用。
	*/
	namespace AssetTypeIds
	{
		inline constexpr AssetTypeId kTexture2D{ HashAssetTypeName(AssetTypeNames::kTexture2D) };
		inline constexpr AssetTypeId kTextureCube{ HashAssetTypeName(AssetTypeNames::kTextureCube) };
		inline constexpr AssetTypeId kStaticMesh{ HashAssetTypeName(AssetTypeNames::kStaticMesh) };
		inline constexpr AssetTypeId kSkinnedMesh{ HashAssetTypeName(AssetTypeNames::kSkinnedMesh) };
		inline constexpr AssetTypeId kSkeleton{ HashAssetTypeName(AssetTypeNames::kSkeleton) };
		inline constexpr AssetTypeId kAnimClip{ HashAssetTypeName(AssetTypeNames::kAnimClip) };
		inline constexpr AssetTypeId kTerrain{ HashAssetTypeName(AssetTypeNames::kTerrain) };
		inline constexpr AssetTypeId kPlacedInstances{ HashAssetTypeName(AssetTypeNames::kPlacedInstances) };
		inline constexpr AssetTypeId kMaterialInstance{ HashAssetTypeName(AssetTypeNames::kMaterialInstance) };
	}
}
