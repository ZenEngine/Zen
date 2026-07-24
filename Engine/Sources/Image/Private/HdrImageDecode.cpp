#include <ZnImage/HdrImageDecode.h>

#include "Formats/ExrDecoder.h"
#include "Formats/HdrDecoder.h"
#include <ZnCore/Containers/Span.h>

#include <ZnImage/Image2D.h>
#include <cstddef>

namespace zen
{
	bool DecodeHdrOrExrImage(Span<const std::byte> fileBytes, Image2D& outImage)
	{
		if (fileBytes.size() < 4)
		{
			return false;
		}
		// EXR magic = 76 2F 31 01(v2.0)。Radiance は "#?"(#?RADIANCE / #?RGBE)。
		const auto* bytes{ reinterpret_cast<const unsigned char*>(fileBytes.data()) };
		if (bytes[0] == 0x76 && bytes[1] == 0x2F && bytes[2] == 0x31 && bytes[3] == 0x01)
		{
			ExrDecoder exr{};
			return exr.Decode(fileBytes, outImage);
		}
		if (bytes[0] == '#' && bytes[1] == '?')
		{
			HdrDecoder hdr{};
			return hdr.Decode(fileBytes, outImage);
		}
		return false;
	}
}
