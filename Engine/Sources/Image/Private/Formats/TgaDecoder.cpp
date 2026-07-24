#include "TgaDecoder.h"
#include "TgaCommon.h"
#include <ZnCore/Math/Color.h>
#include <ZnCore/Containers/Span.h>
#include <ZnImage/Image2D.h>
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <string.h> // for memcpy
#include <utility>
#include <vector>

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
		inline uint8_t Expand5To8(uint8_t v) noexcept {
			return static_cast<uint8_t>((v << 3) | (v >> 2));
		}

		inline Color ConvertA1R5G5B5ToRgba8(const std::uint8_t* pixel)
		{
			const std::uint8_t lo = pixel[0];
			const std::uint8_t hi = pixel[1];

			const std::uint8_t b5 = lo & 0x1Fu;                                     // bits0..4
			const std::uint8_t g5 = ((lo >> 5) & 0x07u) | ((hi & 0x03u) << 3);       // bits5..9 (3 from lo, 2 from hi)
			const std::uint8_t r5 = (hi >> 2) & 0x1Fu;                               // bits10..14
			const std::uint8_t a = (hi & 0x80u) ? 0xFFu : 0x00u;

			return Color(Expand5To8(r5), Expand5To8(g5), Expand5To8(b5), a);
		}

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

		template<size_t BitsPerPixel>
		inline Color ReadPixel(const uint8_t* rawPixels)
		{
			static_assert(BitsPerPixel == 16 || BitsPerPixel == 24 || BitsPerPixel == 32,
				"Unsupported BitsPerPixel for ReadPixel");
			if constexpr (BitsPerPixel == 32)
			{
				return Color(rawPixels[2], rawPixels[1], rawPixels[0], rawPixels[3]);
			}
			else if constexpr (BitsPerPixel == 24)
			{
				return Color(rawPixels[2], rawPixels[1], rawPixels[0]);
			}
			else if constexpr (BitsPerPixel == 16)
			{
				return ConvertA1R5G5B5ToRgba8(rawPixels);
			}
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

		template<size_t BitsPerPixel>
		bool TgaReadBgraRle(const TgaHeader* header, std::size_t bufferLength, Color* textureData)
		{
			constexpr size_t bytesPerPixel = BitsPerPixel / 8;
			const uint8_t* imageData{ GetImageData(header, bufferLength) };
			if (!imageData)
			{
				return false;
			}

			for (int32_t y{ header->imageHeight - 1 }; y >= 0; --y)
			{
				int32_t rleRepeatCount{ 0 };
				int32_t rawRepeatCount{ 0 };
				Color pixelColor{};
				for (int32_t x{ 0 }; x < header->imageWidth; ++x)
				{
					if (rleRepeatCount > 0)
					{
						--rleRepeatCount;
					}
					else if (rawRepeatCount == 0)
					{
						uint8_t runPacket = *imageData++;
						if (IsRle(runPacket))
						{
							rleRepeatCount = GetRleRepeatCount(runPacket);
							rawRepeatCount = 1;
						}
						else
						{
							rawRepeatCount = GetRawRepeatCount(runPacket);
						}
					}
					if(rawRepeatCount > 0)
					{
						pixelColor = ReadPixel<BitsPerPixel>(imageData);
						imageData += bytesPerPixel;
						--rawRepeatCount;
						--rleRepeatCount;
					}

					textureData[y * header->imageWidth + x] = pixelColor;
				}
			}

			return true;
		}

		template<TgaImageOrigin ImageOrigin, size_t BitsPerPixel>
		bool TgaReadPixelsImpl(const TgaHeader* header, std::size_t bufferLength, Color* textureData)
		{
			constexpr size_t bytesPerPixel = BitsPerPixel / 8;

			const uint8_t* const imageData{ GetImageData(header, bufferLength) };
			if (!imageData)
			{
				return false;
			}
			constexpr bool originTop = (ImageOrigin == TgaImageOrigin::TopLeft || ImageOrigin == TgaImageOrigin::TopRight);
			constexpr bool originLeft = (ImageOrigin == TgaImageOrigin::TopLeft || ImageOrigin == TgaImageOrigin::BottomLeft);

			const size_t srcRowBytes{ header->imageWidth * bytesPerPixel };
			for (int32_t y{ 0 }; y < header->imageHeight; ++y)
			{
				// TGA のソースは下から上に格納されているため、対応するソース行は反転
				std::int32_t srcRowIndex;
				if constexpr (originTop)
				{
					srcRowIndex = y;
				}
				else
				{
					srcRowIndex = (header->imageHeight - 1) - y;
				}

				const size_t srcRowStart = static_cast<size_t>(srcRowIndex) * srcRowBytes;
				for (int32_t x{ 0 }; x < header->imageWidth; ++x)
				{
					std::int32_t srcColIndex;
					if constexpr (originLeft)
					{
						srcColIndex = x;
					}
					else
					{
						srcColIndex = (header->imageWidth - 1) - x;
					}
					const size_t srcPixelOffset = srcRowStart + static_cast<size_t>(srcColIndex) * bytesPerPixel;
					const std::uint8_t* bgra = imageData + srcPixelOffset;

					textureData[y * header->imageWidth + x] = ReadPixel<BitsPerPixel>(bgra);
				}
			}
			return true;
		}

		template<size_t BitsPerPixel>
		bool TgaReadPixels(TgaImageOrigin origin, const TgaHeader* header, std::size_t bufferLength, Color* textureData)
		{
			if (origin == TgaImageOrigin::BottomLeft)
			{
				return TgaReadPixelsImpl<TgaImageOrigin::BottomLeft, BitsPerPixel>(header, bufferLength, textureData);
			}
			else if (origin == TgaImageOrigin::TopLeft)
			{
				return TgaReadPixelsImpl<TgaImageOrigin::TopLeft, BitsPerPixel>(header, bufferLength, textureData);
			}
			else if (origin == TgaImageOrigin::BottomRight)
			{
				return TgaReadPixelsImpl<TgaImageOrigin::BottomRight, BitsPerPixel>(header, bufferLength, textureData);
			}
			else if (origin == TgaImageOrigin::TopRight)
			{
				return TgaReadPixelsImpl<TgaImageOrigin::TopRight, BitsPerPixel>(header, bufferLength, textureData);
			}
			else
			{
				return false;
			}
		}
	}

	bool TgaDecoder::Decode(Span<const std::byte> compressedData, Image2D& image)
	{
		image = Image2D();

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

		const TgaImageOrigin origin{ ImageDescToImageOrigin(header->descripter) };

		bool success = false;
		if (TgaImageTypeUtils::IsRleEncoded(imageType))
		{
			// RLEを解凍する。
			if (header->bitsPerPixel == 32)
			{
				success = TgaReadBgraRle<32>(header, compressedData.size(), reinterpret_cast<Color*>(rawData.data()));
			}
			else if (header->bitsPerPixel == 24)
			{
				success = TgaReadBgraRle<24>(header, compressedData.size(), reinterpret_cast<Color*>(rawData.data()));
			}
			else if (header->bitsPerPixel == 16)
			{
				success = TgaReadBgraRle<16>(header, compressedData.size(), reinterpret_cast<Color*>(rawData.data()));
			}
			else
			{
				return false;
			}
		}
		else if(imageType == TgaImageType::Rgb)
		{
			if (header->bitsPerPixel == 32)
			{
				success = TgaReadPixels<32>(origin, header, compressedData.size(), reinterpret_cast<Color*>(rawData.data()));
			}
			else if (header->bitsPerPixel == 24)
			{
				success = TgaReadPixels<24>(origin, header, compressedData.size(), reinterpret_cast<Color*>(rawData.data()));
			}
			else if (header->bitsPerPixel == 16)
			{
				success = TgaReadPixels<16>(origin, header, compressedData.size(), reinterpret_cast<Color*>(rawData.data()));
			}
			else
			{
				return false;
			}
		}
		
		if (!success)
		{
			return false;
		}


		image = Image2D(header->imageWidth, header->imageHeight, RawImageFormat::Rgba8);
		std::memcpy(image.GetMutableData().data(), rawData.data(), rawData.size());
		return true;
	}
}
