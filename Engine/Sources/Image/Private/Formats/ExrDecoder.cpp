#include "ExrDecoder.h"
#include <ZnCore/Containers/Span.h>

#include <ZnImage/Image2D.h>
#include <ZnImageExr/ExrDecode.h> // OpenEXR 境界(例外は lib 内で吸収済み)

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace zen
{
	bool ExrDecoder::Decode(Span<const std::byte> compressedData, Image2D& image)
	{
		uint32_t width{ 0 };
		uint32_t height{ 0 };
		std::vector<float> rgba{};
		if (!DecodeExrToRgba32f(compressedData.data(), compressedData.size(), width, height, rgba))
		{
			image = Image2D{};
			return false;
		}

		image = Image2D{ static_cast<int32_t>(width), static_cast<int32_t>(height), RawImageFormat::Rgba32f };
		image.SetGammaSpace(GammaSpace::Linear); // EXR はシーンリニアが規約
		std::memcpy(image.GetMutableData().data(), rgba.data(), rgba.size() * sizeof(float));
		return true;
	}
}
