#include <ZnTextureCompressorDxt/TextureCompressorDxt.h>
#include <ZnImage/Image.h>
#include <ZnMinimalCore/PixelFormat.h>
#include <nvtt/nvtt.h>
#include <cstdint>
#include <cstddef>



namespace zen
{
	struct TextureCookSettings
	{
		uint32_t srgb : 1 = false;
	};

	namespace
	{
		/**
		* エンジンのピクセル形式から変換したい形式を取得します。
		*/
		nvtt::Format ToNvttFormat(PixelFormat pixelFormat, bool isNormalMap)
		{
			if (pixelFormat == PixelFormat::Bc1Unorm)
			{
				return nvtt::Format_DXT1;
			}
			else if (pixelFormat == PixelFormat::Bc2)
			{
				return nvtt::Format_DXT3;
			}
			else if (pixelFormat == PixelFormat::Bc3 && isNormalMap)
			{
				return nvtt::Format_DXT5n;
			}
			else if (pixelFormat == PixelFormat::Bc3)
			{
				return nvtt::Format_DXT5;
			}
			else if (pixelFormat == PixelFormat::Rgba8Unorm)
			{
				return nvtt::Format_RGBA;
			}
			else if (pixelFormat == PixelFormat::Bc4)
			{
				return nvtt::Format_BC4;
			}
			else if (pixelFormat == PixelFormat::Bc5)
			{
				return nvtt::Format_BC5;
			}
			else
			{
				return nvtt::Format_DXT1;
			}
		}
	}

	class NvttSpanOutputHandler : public nvtt::OutputHandler
	{
	public:
		NvttSpanOutputHandler(std::span<std::byte> buffer)
			: _buffer{ buffer }
			, _currentPos{ 0 }
		{
		}

		void beginImage([[maybe_unused]] int size, 
			[[maybe_unused]] int width, 
			[[maybe_unused]] int height, 
			[[maybe_unused]] int depth, 
			[[maybe_unused]] int face, 
			[[maybe_unused]] int mipLevel) override
		{
		}

		bool writeData(const void* data, int size) override
		{
			if (!data)
			{
				return false;
			}

			// @TODO Check range
			::memcpy(_buffer.data() + _currentPos, data, size);
			_currentPos += size;
			return true;
		}

		void endImage() override {}

	private:
		std::span<std::byte> _buffer;
		std::ptrdiff_t _currentPos;
	};

	class NvttErrorHandler : public nvtt::ErrorHandler
	{
	public:
		virtual void error(nvtt::Error e)
		{
		}
	};

	namespace
	{
		void GenerateMipSharpenedSeparable()
		{

		}

		void CompressImageUsingNvtt(
			const void* sourceData,
			PixelFormat format,
			int32_t width,
			int32_t height,
			bool sRGB,
			bool isNormalMap,
			bool preview,
			std::vector<std::byte>& outCompressedData)
		{
			constexpr bool enableCuda = false;
			nvtt::Context context(enableCuda);

			nvtt::CompressionOptions compressionOptions{};

			nvtt::OutputOptions outputOptions{};
			
			compressionOptions.setQuality(preview ? nvtt::Quality_Fastest : nvtt::Quality_Production);
			compressionOptions.setFormat(ToNvttFormat(format, isNormalMap));

			nvtt::Surface image;

			image.setImage(nvtt::InputFormat::InputFormat_BGRA_8UB, width, height, 1, sourceData);
			image.setWrapMode(nvtt::WrapMode_Mirror);

			
			if (isNormalMap)
			{
				compressionOptions.setColorWeights(1.0f, 1.0f, 0.0f);
			}
			else
			{
				compressionOptions.setColorWeights(1.0f, 1.0f, 1.0f);
			}

			//nvtt::OutputOptions outputOptions{};

			// DDSのHeaderは不要。
			outputOptions.setOutputHeader(false);

			// ファイルではなく、メモリに書き込んでもらう。
			//outputOptions.setOutputHandler();
			//outputOptions.setErrorHandler();

			context.compress(image, 0, 0, compressionOptions, outputOptions);
		}
	}
	void TextureCompressorNvtt::CompressImage(const Image& inImage)
	{
		Image image;
		std::vector<std::byte> raw{};
		// CopyTO
		CompressImageUsingNvtt
		(
			image.AsRgba8().data(),
			PixelFormat::Rgba8Unorm,
			image.GetWidth(),
			image.GetHeight(),
			true,
			false,
			false,
			raw
		);
	}
}
