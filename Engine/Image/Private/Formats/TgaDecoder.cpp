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

		inline const uint8_t* GetImageData(const TgaHeader* header, std::size_t bufferLength)
		{
			if (!header)
			{
				return nullptr;
			}

			if (bufferLength < sizeof(TgaHeader))
			{
				return nullptr;
			}

			// 画像の作成日やシリアル番号などのフィールドデータへのポインタ
			const uint8_t* const idData = (uint8_t*)header + sizeof(TgaHeader);
			// カラーマップ情報を格納するポインタ
			const uint8_t* const colorMap = idData + header->idLength;


			return (const uint8_t*)(colorMap + header->colorMapLength * ((header->colorMapEntrySize + 7) / 8));;
		}

		/** このRLEパケットがRLEであれば、Trueを返します。 */
		inline constexpr bool IsRle(uint8_t rlePacket)
		{
			return rlePacket & 0x80;
		}

		/** このRLEパケットがRLEであれば、Trueを返します。 */
		inline constexpr int32_t GetRleRepeatCount(uint8_t rlePacket)
		{
			return (rlePacket & 0x7F) + 1;
		}

		inline constexpr int32_t GetRawRepeatCount(uint8_t rlePacket)
		{
			return rlePacket + 1;
		}

		bool TgaReadBgra32Rle(const TgaHeader* header, std::size_t bufferLength, uint32_t* textureData)
		{
			const uint8_t* imageData{ GetImageData(header, bufferLength) };
			if (!imageData)
			{
				return false;
			}

			for (int32_t y{ header->imageHeight - 1 }; y >= 0; --y)
			{
				int32_t repeatCount{ 0 };
				uint32_t pixelColor{};
				for (int32_t x{ 0 }; x < header->imageWidth; ++x)
				{
					if (repeatCount > 0)
					{
						--repeatCount;
					}
					else if (repeatCount == 0)
					{
						uint8_t runPacket = *imageData++;
						if (IsRle(runPacket))
						{
							repeatCount = GetRleRepeatCount(runPacket);
						}
						else
						{
							repeatCount = GetRawRepeatCount(runPacket);
						}
					}

					textureData[y * header->imageWidth + x] = pixelColor;
				}
			}
		}

		bool TgaReadBgra32(const TgaHeader* header, std::size_t bufferLength, uint32_t* textureData)
		{
			const uint8_t* const imageData{ GetImageData(header, bufferLength) };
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

		bool TgaReadBgra24(const TgaHeader* header, std::size_t bufferLength, uint32_t* textureData)
		{
			const uint8_t* const imageData{ GetImageData(header, bufferLength) };
			if (!imageData)
			{
				return false;
			}

			for (int32_t y{ 0 }; y < header->imageHeight; ++y)
			{
				for (int32_t x{ 0 }; x < header->imageWidth; ++x)
				{

				}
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

		// @TODO Check int to enum
		TgaImageType imageType{ header->imageType };

		bool success = false;
		if (TgaImageTypeUtils::IsRleEncoded(imageType))
		{
			// RLEを解凍する。
			if (header->bitsPerPixel == 32)
			{

			}
			else if (header->bitsPerPixel == 24)
			{

			}
			else if (header->bitsPerPixel == 16)
			{

			}
		}
		else if(imageType == TgaImageType::Rgb)
		{
			if (header->bitsPerPixel == 32)
			{
				success = TgaReadBgra32(header, compressedData.size(), reinterpret_cast<uint32_t*>(rawData.data()));
			}
			else if (header->bitsPerPixel == 24)
			{
				// BGRからRGBA8に変換する。
				success = TgaReadBgra24(header, compressedData.size(), reinterpret_cast<uint32_t*>(rawData.data()));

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