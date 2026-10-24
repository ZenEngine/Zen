#pragma once
#include <ZnImage/ImageApi.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace zen
{
	/**
	* ハイトマップ/マスク用の **単チャネル 16bit** PNG デコード(Houdini/Gaea/World Machine の標準出力)。
	* 通常の PngDecoder は RGBA8 へ正規化する(16bit は上位 8bit へ落ちる)ため、高さ精度が要る用途は
	* こちらを使う。8bit ソースは ×257 で 16bit へ拡張(値は無変換)、RGB は輝度へ落とす。
	* 成功時: outGray は width*height の u16(行優先 top-left)。失敗(PNG でない/壊れている/巨大)は false。
	*/
	[[nodiscard]] ZNIMAGE_API bool DecodePngGray16(
		Span<const std::byte> file, uint32_t& outWidth, uint32_t& outHeight, std::vector<uint16_t>& outGray);
}
