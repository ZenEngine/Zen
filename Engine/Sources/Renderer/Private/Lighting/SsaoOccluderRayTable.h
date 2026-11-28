#pragma once
#include <ZnCore/Containers/Span.h>
#include <cstdint>

namespace zen
{
	// 円形遮蔽物 AO(r.SSAO.Method 1)の遮蔽 LUT の寸法とレイ数。シェーダ(SsaoCircularOccluder.slang)の定数と一致させること。
	inline constexpr uint32_t kSsaoOccluderRayTableWidth{ 24 };  // 接空間の向き(球面マップ)x
	inline constexpr uint32_t kSsaoOccluderRayTableHeight{ 24 }; // 接空間の向き(球面マップ)y
	inline constexpr uint32_t kSsaoOccluderRayTableDepth{ 16 };  // 遮蔽物の見かけの半径
	inline constexpr uint32_t kSsaoOccluderRayCount{ 16 };       // 1 要素のビット数 = 画素あたりのレイ数

	/**
	* 円形遮蔽物 AO の遮蔽 LUT(24×24×16 要素・16 bit。bit i = レイ i が遮られる)。
	* CORTAO の配布物の表をそのまま埋め込んだもの(SsaoOccluderRayTable.cpp の @thirdparty)。並びは x + y * 24 + z * 576。
	*/
	[[nodiscard]] Span<const uint16_t> SsaoOccluderRayTable();
}
