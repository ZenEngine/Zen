#pragma once

#include <ZnImage/ImageApi.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>

namespace zen
{
	class Image2D;

	enum class ImageFormat : uint8_t
	{
		Tga,
		Png,
	};

	namespace ImageUtils
	{
		[[nodiscard]] ZNIMAGE_API bool DecompressImage(
			Span<const std::byte> compressedData,
			ImageFormat format,
			Image2D& outImage);

		[[nodiscard]] ZNIMAGE_API uint32_t CalcNumMipmaps(
			uint32_t width,
			uint32_t height,
			uint32_t depth,
			bool volumeTexture) noexcept;
	}
}
