#include "HdrDecoder.h"
#include <ZnCore/Containers/Span.h>

#include <ZnImage/Image2D.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

// Radiance HDR デコード。実装は本 .cpp で 1 回だけ展開する(Image モジュール内の stb 実体はここだけ)。
// stb 内部の警告(未使用引数等)はサードパーティに限り抑制する。
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_HDR
#pragma warning(push)
#pragma warning(disable : 4996 4100 4244 4245 4456 4457 4505)
#include <stb_image.h>
#pragma warning(pop)

namespace zen
{
	bool HdrDecoder::Decode(Span<const std::byte> compressedData, Image2D& image)
	{
		if (compressedData.empty() || compressedData.size() > static_cast<size_t>(INT32_MAX))
		{
			return false;
		}

		int width{ 0 };
		int height{ 0 };
		int sourceComponents{ 0 };
		float* const pixels{ stbi_loadf_from_memory(
			reinterpret_cast<const stbi_uc*>(compressedData.data()), static_cast<int>(compressedData.size()),
			&width, &height, &sourceComponents, 4) };
		if (pixels == nullptr || width <= 0 || height <= 0)
		{
			if (pixels != nullptr) { stbi_image_free(pixels); }
			return false;
		}

		image = Image2D{ width, height, RawImageFormat::Rgba32f };
		image.SetGammaSpace(GammaSpace::Linear);
		std::memcpy(image.GetMutableData().data(), pixels,
			static_cast<size_t>(width) * static_cast<size_t>(height) * 4 * sizeof(float));
		stbi_image_free(pixels);
		return true;
	}
}
