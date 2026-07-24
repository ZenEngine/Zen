#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace zen
{
	/**
	* OpenEXR デコードの境界関数(ImageExr 静的 lib)。例外はこの関数の中で吸収され、外へ伝播しない
	* (エンジン側は _HAS_EXCEPTIONS=0 のため)。
	* 成功時: outRgba に RGBA32F(タイトパック、top-left 原点、width*height*4 float)を書き true。
	* 失敗時(EXR でない/壊れている/巨大すぎる): false(out 引数は未定義)。
	*/
	[[nodiscard]] bool DecodeExrToRgba32f(
		const std::byte* data, size_t size,
		uint32_t& outWidth, uint32_t& outHeight, std::vector<float>& outRgba);
}
