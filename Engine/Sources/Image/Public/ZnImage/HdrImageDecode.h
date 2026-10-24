#pragma once

#include <ZnImage/ImageApi.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>

namespace zen
{
	class Image2D;

	/**
	* HDR 画像ファイル(.hdr = Radiance / .exr = OpenEXR)をマジックで判別してデコードする。
	* 成功時: outImage は Rgba32f / Linear。失敗(未知形式・破損): false。
	* 環境マップ(equirect)の取り込みが最初の乗り手(TextureCooker / PreviewEnvironmentMap)。
	*/
	[[nodiscard]] ZNIMAGE_API bool DecodeHdrOrExrImage(Span<const std::byte> fileBytes, Image2D& outImage);
}
