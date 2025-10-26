#include <ZnImage/ImageUtils.h>
#include <ZnImage/Image.h>
#include "Formats/TgaDecoder.h"
#include <ZnMinimalCore/Math/MathUtility.h>

namespace zen
{
	namespace ImageUtils
	{
		bool DecompressImage(std::span<const std::byte> compressedData, ImageFormat format, Image& outImage)
		{
			outImage = Image();

			if (format == ImageFormat::Tga)
			{
				TgaDecoder decoder{};
				return !decoder.Decode(compressedData, outImage);
			}

			return false;
		}


		uint32_t CalcNumMipmaps(uint32_t width, uint32_t height, uint32_t depth, bool volumeTexture)
		{
			return Math::FloorLog2(std::max({ width, height, volumeTexture ? depth : 1 }) + 1);
		}
	}
}
