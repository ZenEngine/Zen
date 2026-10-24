#pragma once

#include <ZnCore/Containers/Span.h>
#include <cstddef>

namespace zen
{
	class Image2D;

	class ExrDecoder
	{
	public:
		[[nodiscard]] bool Decode(Span<const std::byte> compressedData, Image2D& image);
	};
}
