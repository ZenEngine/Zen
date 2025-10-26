#pragma once
#include <cstddef>
#include <span>
#include <optional>

namespace zen
{
	class Image;
	enum class ImageFormat
	{
		Tga,
	};

	namespace ImageUtils
	{
		bool DecompressImage(std::span<const std::byte> compressedData, ImageFormat format, Image& outImage);

		[[nodiscard]] 
		uint32_t CalcNumMipmaps(uint32_t width, uint32_t height, uint32_t depth, bool volumeTexture);
	}
}