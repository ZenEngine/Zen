#include "TgaDecoder.h"
#include "TgaCommon.h"
#include <ZnImage/Image.h>
#include <string.h> // for memcpy
#include <utility>

namespace zen
{
	enum class TgaImageOrigin
	{
		BottomLeft = 0,
		BottomRight = 1,
		TopLeft = 2,
		TopRight = 3,
	};

	namespace
	{
		inline TgaImageOrigin ImageDescToImageOrigin(uint8_t descripter)
		{
			return static_cast<TgaImageOrigin>((descripter & 0x30) >> 4);
		}

		inline const uint32_t* GetImageData(const TgaHeader* header, std::size_t bufferLength)
		{
			if (!header)
			{
				return nullptr;
			}

			if (bufferLength < sizeof(TgaHeader))
			{
				return nullptr;
			}

			const uint8_t* const IdData = (uint8_t*)header + sizeof(TgaHeader);
			const uint8_t* const ColorMap = IdData + header->idLength;
			const uint32_t* const ImageData = (uint32_t*)(ColorMap + (header->colorMapIndex + 4) / 8 * header->colorMapLength);

			//if (bufferLength < offsetToImageData)
			//{
			//	return nullptr;
			//}

			return ImageData;
		}

		bool TgaReadBgra32(const TgaHeader* header, std::size_t bufferLength, uint32_t* textureData)
		{
			const uint32_t* const imageData{ GetImageData(header, bufferLength) };
			if (!imageData)
			{
				return false;
			}

			for (int32_t y{ 0 }; y < header->imageHeight; ++y)
			{
				::memcpy(textureData + y * header->imageWidth, imageData + (header->imageHeight - y - 1) * header->imageWidth, header->imageWidth * 4);
			}
			return true;
		}
	}


	bool TgaDecoder::Decode(std::span<const std::byte> compressedData, Image& image)
	{
		image = Image();

		if (compressedData.empty())
		{
			return false;
		}

		if (compressedData.size() < sizeof(TgaHeader))
		{
			return false;
		}

		const TgaHeader* const header{ reinterpret_cast<const TgaHeader*>(compressedData.data()) };

		std::vector<std::byte> rawData{};
		// @TODO: AddUninitialized
		// @TODO Gray
		rawData.resize(header->imageWidth * header->imageHeight * 4);

		bool success = false;
		if (TgaImageTypeUtils::IsRleEncoded(header->imageType))
		{
			// RLEを解凍する。
		}
		else if(header->imageType == TgaImageType::Rgb)
		{
			if (header->bitsPerPixel == 32)
			{
				success = TgaReadBgra32(header, compressedData.size(), reinterpret_cast<uint32_t*>(rawData.data()));
			}
			else if (header->bitsPerPixel == 24)
			{
				// BGRからRGBA8に変換する。
			}
			else if (header->bitsPerPixel == 16)
			{
				// A1R5G5B5からRGBA8に変換する。
			}
		}
		
		if (!success)
		{
			return false;
		}

		const TgaImageOrigin origin{ ImageDescToImageOrigin(header->descripter) };

		image = Image(header->imageWidth, header->imageHeight, RawImageFormat::Rgba8);
		image.raw = std::move(rawData);
		return true;
	}
}