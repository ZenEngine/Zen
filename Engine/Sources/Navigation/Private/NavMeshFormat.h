#pragma once
#include <cstdint>

// 直列化したナビメッシュ(NavMeshData)のヘッダ。ビルダーとローダーが共有する(Private)。
//   [NavMeshFileHeader][タイル × tileCount: NavMeshTileHeader + dataSize バイト(Detour のタイルデータ)]
// Detour のタイルデータ自体にも magic / 版があり、合わなければ addTile が拒否する。
namespace zen::nav::detail
{
	inline constexpr uint32_t kNavMeshFileMagic{ 0x4D4E4E5Au }; // 'ZNNM'
	inline constexpr uint32_t kNavMeshFileVersion{ 1 };

	struct NavMeshFileHeader final
	{
		uint32_t magic{ kNavMeshFileMagic };
		uint32_t version{ kNavMeshFileVersion };
		float origin[3]{};       // タイル格子の原点(dtNavMeshParams::orig)
		float tileWidth{ 0.0f };
		float tileHeight{ 0.0f };
		uint32_t maxTiles{ 0 };
		uint32_t maxPolysPerTile{ 0 };
		uint32_t tileCount{ 0 };
	};

	struct NavMeshTileHeader final
	{
		int32_t tileX{ 0 };
		int32_t tileZ{ 0 };
		uint32_t dataSize{ 0 };
	};
}
