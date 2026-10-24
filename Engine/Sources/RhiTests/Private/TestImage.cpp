#include "TestImage.h"

#include <ZnCore/Misc/ThirdPartyWarnings.h>

// stb の実体はこの .cpp で 1 回だけ展開する(RhiTests は Image モジュールに依存しない)。
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_ONLY_PNG
#define STBI_ONLY_HDR
ZEN_THIRD_PARTY_INCLUDES_START
#include <stb_image_write.h>
#include <stb_image.h>
ZEN_THIRD_PARTY_INCLUDES_END

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

namespace zen::test
{
	namespace
	{
		// stb のコールバック型は int を取る(サードパーティの署名)。
		void WriteCallback(void* context, void* data, int size)
		{
			auto* buffer{ static_cast<std::vector<uint8_t>*>(context) };
			const auto* bytes{ static_cast<const uint8_t*>(data) };
			buffer->insert(buffer->end(), bytes, bytes + size);
		}

		[[nodiscard]] bool WriteFile(const std::vector<uint8_t>& encoded, const char* path)
		{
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

	bool SavePng(const TestImage& image, const char* path)
	{
		if (image.width == 0 || image.height == 0)
		{
			return false;
		}

		// stbにメモリへPNGエンコードさせ、ファイルへはこちらで書く(FileSystem依存を避ける)。
		std::vector<uint8_t> encoded{};
		const int32_t result{ stbi_write_png_to_func(
			&WriteCallback, &encoded,
			static_cast<int32_t>(image.width), static_cast<int32_t>(image.height),
			4, image.rgba.data(), static_cast<int32_t>(image.width * 4)) };
		if (result == 0 || encoded.empty())
		{
			return false;
		}
		return WriteFile(encoded, path);
	}

	bool SaveHdr(const TestImageF& image, const char* path)
	{
		if (image.width == 0 || image.height == 0)
		{
			return false;
		}

		// Radiance RGBE の非圧縮形式で書く(同梱の stb_image_write は STBI_WRITE_NO_STDIO で HDR 書き出しまで無効になるため)。
		const std::string header{ "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y " + std::to_string(image.height) + " +X " + std::to_string(image.width) + "\n" };
		std::vector<uint8_t> encoded(header.begin(), header.end());
		encoded.reserve(encoded.size() + static_cast<size_t>(image.width) * image.height * 4);
		for (uint32_t y{ 0 }; y < image.height; ++y)
		{
			for (uint32_t x{ 0 }; x < image.width; ++x)
			{
				const float* p{ image.PixelAt(x, y) };
				const float maxComponent{ (std::max)({ p[0], p[1], p[2] }) };
				uint8_t rgbe[4]{};
				if (maxComponent > 1e-32f)
				{
					int32_t exponent{ 0 };
					const float scale{ std::frexp(maxComponent, &exponent) * 256.0f / maxComponent };
					for (uint32_t c{ 0 }; c < 3; ++c)
					{
						rgbe[c] = static_cast<uint8_t>((std::max)(0.0f, p[c]) * scale);
					}
					rgbe[3] = static_cast<uint8_t>(exponent + 128);
				}
				encoded.insert(encoded.end(), rgbe, rgbe + 4);
			}
		}
		return WriteFile(encoded, path);
	}

	bool DecodePng(const uint8_t* data, size_t size, TestImage& outImage)
	{
		if (!data || size == 0 || size > static_cast<size_t>(INT_MAX))
		{
			return false;
		}

		int32_t width{ 0 };
		int32_t height{ 0 };
		int32_t components{ 0 };
		stbi_uc* const pixels{ stbi_load_from_memory(data, static_cast<int32_t>(size), &width, &height, &components, 4) };
		if (!pixels)
		{
			return false;
		}

		outImage.width = static_cast<uint32_t>(width);
		outImage.height = static_cast<uint32_t>(height);
		outImage.rgba.assign(pixels, pixels + static_cast<size_t>(width) * height * 4);
		stbi_image_free(pixels);
		return true;
	}

	bool DecodeHdr(const uint8_t* data, size_t size, TestImageF& outImage)
	{
		if (!data || size == 0 || size > static_cast<size_t>(INT_MAX))
		{
			return false;
		}

		int32_t width{ 0 };
		int32_t height{ 0 };
		int32_t components{ 0 };
		float* const pixels{ stbi_loadf_from_memory(data, static_cast<int32_t>(size), &width, &height, &components, 4) };
		if (!pixels)
		{
			return false;
		}

		outImage.width = static_cast<uint32_t>(width);
		outImage.height = static_cast<uint32_t>(height);
		outImage.rgba.assign(pixels, pixels + static_cast<size_t>(width) * height * 4);
		stbi_image_free(pixels);
		return true;
	}
}
