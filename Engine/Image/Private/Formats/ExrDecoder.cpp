#include "ExrDecoder.h"
#include <ImfRgbaFile.h>

namespace zen
{
	namespace
	{
		class ExrSpanStream : public Imf::IStream
		{
		public:
			ExrSpanStream(std::span<const std::byte> stream)
				: Imf::IStream("")
			{
			}

			bool read(char c[/*n*/], int n)
			{
				return true;
			}

			uint64_t tellg()
			{
				return 0;
			}

			void seekg(uint64_t pos)
			{

			}
		};
	}

	bool ExrDecoder::Decode(std::span<const std::byte> compressedData, Image& image)
	{
		ExrSpanStream stream{ compressedData };
		Imf::RgbaInputFile file{ stream };
		Imath::Box2i dw{ file.dataWindow() };

		//file.setFrameBuffer();
		//file.readPixels();

		return true;
	}
}