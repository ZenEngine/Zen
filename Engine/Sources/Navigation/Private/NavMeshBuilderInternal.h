#pragma once
#include <ZnNavigation/NavigationTypes.h>
#include <ZnCore/Strings/String.h>
#include <ZnCore/Misc/ThirdPartyWarnings.h>

ZEN_THIRD_PARTY_INCLUDES_START
#include <Recast.h>
ZEN_THIRD_PARTY_INCLUDES_END

#include <cmath>
#include <cstdint>

// ビルダーとナビメッシュ(空の初期化)が共有する格子の設定(Private)。
namespace zen::nav::detail
{
	// 歩けるポリゴン・リンクの印(Detour のフィルタは flags が 0 のポリゴンを通さない)。
	inline constexpr uint16_t kNavPolyFlagWalk{ 0x01 };

	/** 設定から決まる格子(ワールド原点に固定)と Recast の設定。 */
	struct NavBuildGrid final
	{
		rcConfig config{};
		float tileWorld{ 0.0f };
		float border{ 0.0f };
		uint32_t maxTiles{ 0 };
		uint32_t maxPolysPerTile{ 0 };

		bool Prepare(const NavBuildSettings& settings, String& error);

		[[nodiscard]] int32_t TileOf(const float coordinate) const
		{
			return static_cast<int32_t>(std::floor(coordinate / tileWorld));
		}
	};
}
