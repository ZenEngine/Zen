#include "ExrDecoder.h"

#include <ZnImage/Image2D.h>

namespace zen
{
	bool ExrDecoder::Decode(
		[[maybe_unused]] Span<const std::byte> compressedData,
		Image2D& image)
	{
		image = Image2D{};
		return false;
	}
}
