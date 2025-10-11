#include <ZnImage/ImageUtils.h>
#include <ZnImage/Image.h>
#include "Formats/TgaDecoder.h"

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
	}
}
