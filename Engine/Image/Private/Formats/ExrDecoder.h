#pragma once
#include <ZnMinimalCore/Span.h>

namespace zen
{
	struct Image;
	class ExrDecoder
	{
	public:
		bool Decode(std::span<const std::byte> compressedData, Image& image);
	};
}