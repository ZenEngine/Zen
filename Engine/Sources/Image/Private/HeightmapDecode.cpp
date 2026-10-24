#include <ZnImage/HeightmapDecode.h>

#include <cstring>
#include <png.h>

namespace zen
{
	bool DecodePngGray16(Span<const std::byte> file, uint32_t& outWidth, uint32_t& outHeight, std::vector<uint16_t>& outGray)
	{
		if (file.size() < 8)
		{
			return false;
		}
		png_image image;
		std::memset(&image, 0, sizeof(image));
		image.version = PNG_IMAGE_VERSION;
		if (png_image_begin_read_from_memory(&image, file.data(), file.size()) == 0)
		{
			return false;
		}
		constexpr uint32_t kMaxExtent{ 16384 };
		if (image.width == 0 || image.height == 0 || image.width > kMaxExtent || image.height > kMaxExtent)
		{
			png_image_free(&image);
			return false;
		}
		// 16bit ソース(FLAG_LINEAR)は LINEAR_Y = 2B/ch のまま(libpng は 16bit 入力を線形とみなし値を変えない)。
		// 8bit ソースに LINEAR_Y を頼むと sRGB→線形の変換が掛かる(高さの意味が壊れる)ので、
		// 8bit は GRAY(1B)で読んで ×257 で拡張する。
		const bool sixteen{ (image.format & PNG_FORMAT_FLAG_LINEAR) != 0 };
		image.format = sixteen ? PNG_FORMAT_LINEAR_Y : PNG_FORMAT_GRAY;
		const size_t count{ static_cast<size_t>(image.width) * image.height };
		const size_t stride{ static_cast<size_t>(PNG_IMAGE_ROW_STRIDE(image)) }; // 要素数(LINEAR は u16 単位)
		std::vector<uint16_t> buffer16{};
		std::vector<uint8_t> buffer8{};
		void* target{ nullptr };
		if (sixteen)
		{
			buffer16.resize(stride * image.height);
			target = buffer16.data();
		}
		else
		{
			buffer8.resize(stride * image.height);
			target = buffer8.data();
		}
		if (png_image_finish_read(&image, nullptr, target, 0, nullptr) == 0)
		{
			png_image_free(&image);
			return false;
		}
		outWidth = image.width;
		outHeight = image.height;
		outGray.resize(count);
		for (uint32_t y = 0; y < image.height; ++y)
		{
			for (uint32_t x = 0; x < image.width; ++x)
			{
				outGray[static_cast<size_t>(y) * image.width + x] = sixteen
					? buffer16[static_cast<size_t>(y) * stride + x]
					: static_cast<uint16_t>(buffer8[static_cast<size_t>(y) * stride + x] * 257u);
			}
		}
		return true;
	}
}
