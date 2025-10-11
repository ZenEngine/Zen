#pragma once
#include <ZnMinimalCore/Span.h>

namespace zen
{
	struct Image;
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
		bool Decode(std::span<const std::byte> compressedData, Image& image);

	};
}