#include "PngDecoder.h"
#include <ZnCore/Containers/Span.h>

#include <ZnImage/Image2D.h>

#include <cstddef>
#include <cstdint>
#include <png.h>

#include <cstring>
#include <limits>

namespace zen
{
	// libpng の簡易 API(png_image)で一括デコードする。パレット / グレースケール / 16bit /
	// インターレース / tRNS(パレット透過)を libpng 側で RGBA8 へ正規化させるので、
	// ここでは形式分岐を持たない(16bit は上位 8bit へスケールダウンされる)。
	// エラーハンドリングも簡易 API が setjmp を内包するため、戻り値チェックだけでよい。
	bool PngDecoder::Decode(Span<const std::byte> compressedData, Image2D& image)
	{
		if (compressedData.empty())
		{
			return false;
		}

		png_image pngImage;
		std::memset(&pngImage, 0, sizeof(pngImage));
		pngImage.version = PNG_IMAGE_VERSION;

		if (png_image_begin_read_from_memory(&pngImage, compressedData.data(), compressedData.size()) == 0)
		{
			return false; // 署名不一致・壊れたヘッダ等(begin 失敗時に内部状態は解放済み)
		}

		pngImage.format = PNG_FORMAT_RGBA;

		// 異常な寸法を弾く(乗算オーバーフローと巨大確保の防止。実用上 64K 超のテクスチャは扱わない)。
		constexpr uint32_t kMaxExtent{ 65536 };
		if (pngImage.width == 0 || pngImage.height == 0
			|| pngImage.width > kMaxExtent || pngImage.height > kMaxExtent)
		{
			png_image_free(&pngImage);
			return false;
		}

		image = Image2D{
			static_cast<int32_t>(pngImage.width),
			static_cast<int32_t>(pngImage.height),
			RawImageFormat::Rgba8 };

		// row_stride = 0 は密なデフォルト行幅。colormap は使わない(RGBA 直行)。
		if (png_image_finish_read(&pngImage, nullptr, image.GetMutableData().data(), 0, nullptr) == 0)
		{
			image = Image2D();
			return false; // finish_read は失敗時に内部状態を解放済み(png_image_free 不要)
		}
		return true;
	}
}
