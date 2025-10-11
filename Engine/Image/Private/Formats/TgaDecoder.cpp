#include "TgaDecoder.h"
#include "TgaCommon.h"
#include <ZnImage/Image.h>
#include <string.h> // for memcpy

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

		inline const std::byte* GetImageData(const TgaHeader* header, std::size_t bufferLength)
		{
			if (!header)
			{
				return nullptr;
			}

			if (bufferLength < sizeof(TgaHeader))
			{
				return nullptr;
			}

			const int64_t colorMapEntryBytes = (header->colorMapSize + 7) / 8;
			const int64_t colorMapBytes = colorMapEntryBytes * header->colorMapLength;

			const std::size_t offsetToImageData = sizeof(TgaHeader) + header->idLength + colorMapBytes;

			if (bufferLength < offsetToImageData)
			{
				return nullptr;
			}

			return reinterpret_cast<const std::byte*>(header) + offsetToImageData;
		}

		bool TgaReadBgra32(const TgaHeader* header, std::size_t bufferLength, uint32_t* textureData)
		{
			const std::byte* const imageData{ GetImageData(header, bufferLength) };
			if (!imageData)
			{
				return false;
			}

			for (int32_t y{ 0 }; y < header->imageHeight; ++y)
			{
				::memcpy(textureData + header->imageWidth * y, imageData + (header->imageHeight - y - 1), header->imageWidth * 4);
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
			if (header->bitPerPixel == 32)
			{
				success = TgaReadBgra32(header, compressedData.size(), reinterpret_cast<uint32_t*>(rawData.data()));
			}
			else if (header->bitPerPixel == 24)
			{
				// BGRからRGBA8に変換する。
			}
			else if (header->bitPerPixel == 16)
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
		return true;
	}
}