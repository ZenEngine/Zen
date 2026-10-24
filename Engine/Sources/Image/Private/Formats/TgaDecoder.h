#pragma once

#include <ZnCore/Containers/Span.h>
#include <cstddef>

namespace zen
{
	class Image2D;

	enum class ImageResult
	{
		Success,
		FormatError,
		SizeError,
		UnsupportedError,
		UnsupportedColor,
		NotEnoughData,
		IoError,
	};

	class TgaDecoder
	{
	public:
		[[nodiscard]] bool Decode(Span<const std::byte> compressedData, Image2D& image);
	};
}
