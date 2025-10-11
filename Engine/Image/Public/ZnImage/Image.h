#pragma once
#include <ZnMinimalCore/Color.h>
#include <ZnMinimalCore/Span.h>
#include <cstddef>
#include <cstdint>
#include <vector>
#include <cassert>

namespace zen
{

	enum class RawImageFormat
	{
		G8,
		G16,
		Rgba8,
		Rgba16f,
		Rgba32f,
	};

	enum class GammaSpace
	{
		Linear,
	};

	class ImageView
	{
	public:
		ImageView() = default;

	private:

	};

	class Image
	{
	public:
		Image() = default;
		Image(const Image&) = default;
		Image& operator=(const Image&) = default;

		Image(int32_t width, int32_t height, int32_t numSlices, RawImageFormat format)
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
			assert(_format == RawImageFormat::G8);
			return { reinterpret_cast<uint8_t*>(_raw.data()), _raw.size() };
		}


		std::span<const uint8_t> AsG8() const
		{
			assert(_format == RawImageFormat::G8);
			return { reinterpret_cast<const uint8_t*>(_raw.data()), _raw.size() };
		}

		std::span<uint16_t> AsG16()
		{
			assert(_format == RawImageFormat::G16);
			return { reinterpret_cast<uint16_t*>(_raw.data()), _raw.size() / sizeof(uint16_t) };
		}

		std::span<const uint16_t> AsG16() const
		{
			assert(_format == RawImageFormat::G16);
			return { reinterpret_cast<const uint16_t*>(_raw.data()), _raw.size() / sizeof(uint16_t) };
		}

		std::span<Color> AsRgba8()
		{
			assert(_format == RawImageFormat::Rgba8);
			return { reinterpret_cast<Color*>(_raw.data()), _raw.size() / sizeof(Color) };
		}

		std::span<const Color> AsRgba8() const
		{
			assert(_format == RawImageFormat::Rgba8);
			return { reinterpret_cast<const Color*>(_raw.data()), _raw.size() / sizeof(Color) };
		}

		std::span<LinearColor> AsRgba32f()
		{
			assert(_format == RawImageFormat::Rgba32f);
			return { reinterpret_cast<LinearColor*>(_raw.data()), _raw.size() / sizeof(LinearColor) };
		}

		std::span<const LinearColor> AsRgba32f() const
		{
			assert(_format == RawImageFormat::Rgba32f);
			return { reinterpret_cast<const LinearColor*>(_raw.data()), _raw.size() / sizeof(LinearColor) };
		}

	private:
		int32_t _width{};
		int32_t _height{};
		int32_t _numSlices{};
		RawImageFormat  _format{ RawImageFormat::Rgba8 };
		std::vector<std::byte> _raw{};
	};
}