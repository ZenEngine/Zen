#include <ZnImage/ImageUtils.h>

#include "Formats/PngDecoder.h"
#include "Formats/TgaDecoder.h"
#include <ZnCore/Containers/Span.h>
#include <ZnImage/Image2D.h>
#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>

namespace zen
{
	namespace ImageUtils
	{
		bool DecompressImage(Span<const std::byte> compressedData, ImageFormat format, Image2D& outImage)
		{
			outImage = Image2D();

			if (format == ImageFormat::Tga)
			{
				TgaDecoder decoder{};
				return decoder.Decode(compressedData, outImage);
			}
			if (format == ImageFormat::Png)
			{
				PngDecoder decoder{};
				return decoder.Decode(compressedData, outImage);
			}

			return false;
		}

		uint32_t CalcNumMipmaps(uint32_t width, uint32_t height, uint32_t depth, bool volumeTexture) noexcept
		{
			if (width == 0 || height == 0 || (volumeTexture && depth == 0))
			{
				return 0;
			}

			const uint32_t maxExtent{ (std::max)({ width, height, volumeTexture ? depth : 1u }) };
			return std::bit_width(maxExtent);
		}
	}
}
