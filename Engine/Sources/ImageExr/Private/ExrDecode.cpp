#include <ZnImageExr/ExrDecode.h>

// OpenEXR(例外を使う)。本 TU は /EHsc(ImageExr.sharpmake.cs)。
// RGBA 簡易 API(ImfRgbaFile)で half RGBA として読み、float RGBA へ展開する。
// チャンネル欠け(RGB のみ等)は簡易 API が補完する(A=1)。
#include <ImfRgbaFile.h>
#include <ImfArray.h>
#include <ImfIO.h>

#include <algorithm>
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace zen
{
	namespace
	{
		/** メモリ上の EXR を読む Imf::IStream(コピーなし)。 */
		class MemoryIStream final : public Imf::IStream
		{
		public:
			MemoryIStream(const char* data, const uint64_t size)
				: Imf::IStream{ "<memory>" }
				, _data{ data }
				, _size{ size }
			{
			}

			bool read(char c[], int n) override
			{
				if (_position + static_cast<uint64_t>(n) > _size)
				{
					throw std::runtime_error("EXR: unexpected end of stream");
				}
				std::memcpy(c, _data + _position, static_cast<size_t>(n));
				_position += static_cast<uint64_t>(n);
				return _position < _size;
			}

			uint64_t tellg() override { return _position; }
			void seekg(uint64_t pos) override { _position = pos; }

		private:
			const char* _data{ nullptr };
			uint64_t _size{ 0 };
			uint64_t _position{ 0 };
		};
	}

	bool DecodeExrToRgba32f(
		const std::byte* data, const size_t size,
		uint32_t& outWidth, uint32_t& outHeight, std::vector<float>& outRgba)
	{
		if (data == nullptr || size < 8)
		{
			return false;
		}
		try
		{
			MemoryIStream stream{ reinterpret_cast<const char*>(data), static_cast<uint64_t>(size) };
			Imf::RgbaInputFile file{ stream };
			const Imath::Box2i dataWindow{ file.dataWindow() };
			const int64_t width{ static_cast<int64_t>(dataWindow.max.x) - dataWindow.min.x + 1 };
			const int64_t height{ static_cast<int64_t>(dataWindow.max.y) - dataWindow.min.y + 1 };
			constexpr int64_t kMaxExtent{ 16384 }; // 巨大確保の防止(equirect 16K まで)
			if (width <= 0 || height <= 0 || width > kMaxExtent || height > kMaxExtent)
			{
				return false;
			}

			Imf::Array2D<Imf::Rgba> pixels{ static_cast<long>(height), static_cast<long>(width) };
			file.setFrameBuffer(
				&pixels[0][0] - dataWindow.min.x - static_cast<int64_t>(dataWindow.min.y) * width,
				1, static_cast<size_t>(width));
			file.readPixels(dataWindow.min.y, dataWindow.max.y);

			outWidth = static_cast<uint32_t>(width);
			outHeight = static_cast<uint32_t>(height);
			outRgba.resize(static_cast<size_t>(width) * static_cast<size_t>(height) * 4);
			float* dst{ outRgba.data() };
			for (int64_t y{ 0 }; y < height; ++y)
			{
				const Imf::Rgba* row{ &pixels[static_cast<long>(y)][0] };
				for (int64_t x{ 0 }; x < width; ++x)
				{
					*dst++ = static_cast<float>(row[x].r);
					*dst++ = static_cast<float>(row[x].g);
					*dst++ = static_cast<float>(row[x].b);
					*dst++ = static_cast<float>(row[x].a);
				}
			}
			return true;
		}
		catch (...)
		{
			// 例外はここで吸収する(壊れたファイル/非 EXR/メモリ不足)。呼び出し側は false で分岐。
			return false;
		}
	}
}
