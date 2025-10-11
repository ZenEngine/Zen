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
	}
}