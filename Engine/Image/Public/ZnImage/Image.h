#pragma once
#include <ZnMinimalCore/Math/Color.h>
#include <ZnMinimalCore/Span.h>
#include <ZnMinimalCore/AssertionMacros.h>
#include <cstddef>
#include <cstdint>
#include <vector>


namespace zen
{
	class Image;
	enum class RawImageFormat
	{
		G8,
		G16,
		Rgba8,
		Rgba16f,
		Rgba32f,
	};

	enum class GammaSpace : uint8_t
	{
		Linear,
		Pow22,
		Srgb,
	};

	class ImageView2D
	{
	public:
		[[nodiscard]] int32_t GetWidth() const { return _width; }
		[[nodiscard]] int32_t GetHeight() const { return _height; }

		std::span<const LinearColor> AsRgba32f() const
		{
			ZEN_EXPECTS(_format == RawImageFormat::Rgba32f);
			return { reinterpret_cast<const LinearColor*>(_rawData), _rawDataSize / sizeof(LinearColor) };
		}

		LinearColor& GetPixels(int32_t x, int32_t y)
		{
			return *(reinterpret_cast<LinearColor*>(_rawData) + y * _width + x);
		}

		const LinearColor& GetPixels(int32_t x, int32_t y) const
		{
			return *(reinterpret_cast<const LinearColor*>(_rawData) + y * _width + x);
		}

	private:
		int32_t _width{};
		int32_t _height{};
		RawImageFormat  _format{ RawImageFormat::Rgba8 };
		std::byte* _rawData{};
		std::size_t _rawDataSize{};
	};

	class ImageView
	{
	public:
		ImageView() = default;
		ImageView(const Image& image);

		[[nodiscard]] int32_t GetWidth() const { return _width; }
		[[nodiscard]] int32_t GetHeight() const { return _height; }
		const std::byte* GetData() const { return _rawData; }
		std::size_t GetSize() const { return _rawDataSize; }

		ImageView2D GetSlice(int32_t sliceIndex) const;

	private:
		int32_t _width{};
		int32_t _height{};
		RawImageFormat  _format{ RawImageFormat::Rgba8 };
		const std::byte* _rawData{};
		std::size_t _rawDataSize{};
	};


	class Image
	{
	public:
		Image() = default;
		Image(const Image&) = default;
		Image& operator=(const Image&) = default;

		Image(int32_t width, int32_t height, int32_t numSlices, RawImageFormat format)
			: _width{ width }
			, _height{ height }
			, _numSlices{ numSlices }
			, _format{ format }
		{
		}

		Image(int32_t width, int32_t height, RawImageFormat format)
			: Image{ width, height, 1, format }
		{
		}

		[[nodiscard]] int32_t GetWidth() const
		{
			return _width;
		}

		[[nodiscard]] int32_t GetHeight() const
		{
			return _height;
		}

		std::span<uint8_t> AsG8()
		{
			ZEN_EXPECTS(_format == RawImageFormat::G8);
			return { reinterpret_cast<uint8_t*>(raw.data()), raw.size() };
		}


		std::span<const uint8_t> AsG8() const
		{
			ZEN_EXPECTS(_format == RawImageFormat::G8);
			return { reinterpret_cast<const uint8_t*>(raw.data()), raw.size() };
		}

		std::span<uint16_t> AsG16()
		{
			ZEN_EXPECTS(_format == RawImageFormat::G16);
			return { reinterpret_cast<uint16_t*>(raw.data()), raw.size() / sizeof(uint16_t) };
		}

		std::span<const uint16_t> AsG16() const
		{
			ZEN_EXPECTS(_format == RawImageFormat::G16);
			return { reinterpret_cast<const uint16_t*>(raw.data()), raw.size() / sizeof(uint16_t) };
		}

		std::span<Color> AsRgba8()
		{
			ZEN_EXPECTS(_format == RawImageFormat::Rgba8);
			return { reinterpret_cast<Color*>(raw.data()), raw.size() / sizeof(Color) };
		}

		std::span<const Color> AsRgba8() const
		{
			ZEN_EXPECTS(_format == RawImageFormat::Rgba8);
			return { reinterpret_cast<const Color*>(raw.data()), raw.size() / sizeof(Color) };
		}

		std::span<LinearColor> AsRgba32f()
		{
			ZEN_EXPECTS(_format == RawImageFormat::Rgba32f);
			return { reinterpret_cast<LinearColor*>(raw.data()), raw.size() / sizeof(LinearColor) };
		}

		std::span<const LinearColor> AsRgba32f() const
		{
			ZEN_EXPECTS(_format == RawImageFormat::Rgba32f);
			return { reinterpret_cast<const LinearColor*>(raw.data()), raw.size() / sizeof(LinearColor) };
		}

		RawImageFormat GetImageFormat() const { return _format; }
		GammaSpace GetGammaSpace() const { return _gammaSpace; }

		std::vector<std::byte> raw{};

	private:
		int32_t _width{};
		int32_t _height{};
		int32_t _numSlices{};
		RawImageFormat  _format{ RawImageFormat::Rgba8 };
		GammaSpace _gammaSpace{};
	};

	inline ImageView::ImageView(const Image& image)
	{
		_width = image.GetWidth();
		_height = image.GetHeight();
		_format = image.GetImageFormat();
		_rawData = image.raw.data();
		_rawDataSize = image.raw.size();
	}
}