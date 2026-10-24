#pragma once

#include <ZnCore/Containers/Span.h>
#include <cstddef>

namespace zen
{
	class Image2D;

	/** Radiance HDR(.hdr)デコーダ(stb_image)。出力は Rgba32f / Linear。 */
	class HdrDecoder
	{
	public:
		[[nodiscard]] bool Decode(Span<const std::byte> compressedData, Image2D& image);
	};
}
