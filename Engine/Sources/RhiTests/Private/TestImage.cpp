#include "TestImage.h"
#include <vector>
#include <cstdint>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include <stb_image_write.h>

#include <cstdio>

namespace zen::test
{
	namespace
	{
		void WriteCallback(void* context, void* data, int size)
		{
			auto* buffer{ static_cast<std::vector<uint8_t>*>(context) };
			const auto* bytes{ static_cast<const uint8_t*>(data) };
			buffer->insert(buffer->end(), bytes, bytes + size);
		}
	}

	bool SavePng(const TestImage& image, const char* path)
	{
		if (image.width == 0 || image.height == 0)
		{
			return false;
		}

		// stbにメモリへPNGエンコードさせ、ファイルへはこちらで書く(FileSystem依存を避ける)。
		std::vector<uint8_t> encoded{};
		const int result{ stbi_write_png_to_func(
			&WriteCallback, &encoded,
			static_cast<int>(image.width), static_cast<int>(image.height),
			4, image.rgba.data(), static_cast<int>(image.width * 4)) };
		if (result == 0 || encoded.empty())
		{
			return false;
		}

		std::FILE* file{ nullptr };
		if (::fopen_s(&file, path, "wb") != 0 || !file)
		{
			return false;
		}
		const size_t written{ std::fwrite(encoded.data(), 1, encoded.size(), file) };
		std::fclose(file);
		return written == encoded.size();
	}
}
