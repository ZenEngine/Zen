#pragma once
#include <ZnCore/Containers/Span.h>
#include <cstdint>

namespace zen
{
	/**
	* SSR のレイ生成に使うブルーノイズの基底値(128×128 画素 × 2 次元・8 bit。(v + 0.5) / 256 が [0, 1) の値)。
	* FidelityFX SSSR の表から前計算したもの(SsrBlueNoiseTable.cpp の @thirdparty)。並びは ((y & 127) * 128 + (x & 127)) * 2 + 次元。
	*/
	[[nodiscard]] Span<const uint8_t> SsrBlueNoiseTable();
}
