#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Color.h>
#include <ZnImage/Image2D.h>

#include <algorithm>
#include <cstdint>
#include <cstddef>

namespace zen
{
	namespace
	{
		[[nodiscard]] uint32_t CheckedExtent(int32_t value)
		{
			ZEN_EXPECTS(value > 0);
			return static_cast<uint32_t>(value);
		}

		[[nodiscard]] size_t PixelCount(uint32_t width, uint32_t height) noexcept
		{
			return static_cast<size_t>(width) * static_cast<size_t>(height);
		}
	}

	uint32_t BytesPerPixel(RawImageFormat format) noexcept
	{
		switch (format)
		{
		case RawImageFormat::G8:
			return 1;
		case RawImageFormat::G16:
			return 2;
		case RawImageFormat::Rgba8:
			return 4;
		case RawImageFormat::Rgba16f:
			return 8;
		case RawImageFormat::Rgba32f:
			return 16;
		default:
			return 0;
		}
	}

	uint32_t CalcMipExtent(uint32_t baseExtent, uint32_t mipIndex) noexcept
	{
		return (std::max)(1u, baseExtent >> mipIndex);
	}

	size_t CalcImageDataSize(uint32_t width, uint32_t height, RawImageFormat format) noexcept
	{
		return PixelCount(width, height) * BytesPerPixel(format);
	}

	ImageView2D::ImageView2D(
		int32_t width,
		int32_t height,
		RawImageFormat format,
		GammaSpace gammaSpace,
		const std::byte* rawData,
		size_t rawDataSize) noexcept
		: _width{ width }
		, _height{ height }
		, _format{ format }
		, _gammaSpace{ gammaSpace }
		, _rawData{ rawData }
		, _rawDataSize{ rawDataSize }
	{
	}

	Span<const uint8_t> ImageView2D::AsG8() const
	{
		ZEN_EXPECTS(_format == RawImageFormat::G8);
		return { reinterpret_cast<const uint8_t*>(_rawData), _rawDataSize };
	}

	Span<const uint16_t> ImageView2D::AsG16() const
	{
		ZEN_EXPECTS(_format == RawImageFormat::G16);
		return { reinterpret_cast<const uint16_t*>(_rawData), _rawDataSize / sizeof(uint16_t) };
	}

	Span<const Color> ImageView2D::AsRgba8() const
	{
		ZEN_EXPECTS(_format == RawImageFormat::Rgba8);
		return { reinterpret_cast<const Color*>(_rawData), _rawDataSize / sizeof(Color) };
	}

	Span<const LinearColor> ImageView2D::AsRgba32f() const
	{
		ZEN_EXPECTS(_format == RawImageFormat::Rgba32f);
		return { reinterpret_cast<const LinearColor*>(_rawData), _rawDataSize / sizeof(LinearColor) };
	}

	const Color& ImageView2D::GetRgba8Pixel(int32_t x, int32_t y) const
	{
		ZEN_EXPECTS(_format == RawImageFormat::Rgba8);
		ZEN_EXPECTS(x >= 0 && x < _width);
		ZEN_EXPECTS(y >= 0 && y < _height);
		return AsRgba8()[static_cast<size_t>(y) * static_cast<size_t>(_width) + static_cast<size_t>(x)];
	}

	const LinearColor& ImageView2D::GetRgba32fPixel(int32_t x, int32_t y) const
	{
		ZEN_EXPECTS(_format == RawImageFormat::Rgba32f);
		ZEN_EXPECTS(x >= 0 && x < _width);
		ZEN_EXPECTS(y >= 0 && y < _height);
		return AsRgba32f()[static_cast<size_t>(y) * static_cast<size_t>(_width) + static_cast<size_t>(x)];
	}

	Image2D::~Image2D() = default;

	Image2D::Image2D(const Image2D&) = default;

	Image2D::Image2D(Image2D&&) noexcept = default;

	Image2D& Image2D::operator=(const Image2D&) = default;

	Image2D& Image2D::operator=(Image2D&&) noexcept = default;

	Image2D::Image2D(int32_t width, int32_t height, RawImageFormat format)
		: _width{ width }
		, _height{ height }
		, _format{ format }
	{
		const uint32_t checkedWidth{ CheckedExtent(width) };
		const uint32_t checkedHeight{ CheckedExtent(height) };
		_raw.resize(CalcImageDataSize(checkedWidth, checkedHeight, format));
	}

	ImageView2D Image2D::GetView() const noexcept
	{
		return ImageView2D{ _width, _height, _format, _gammaSpace, _raw.data(), _raw.size() };
	}

	Span<const std::byte> Image2D::GetData() const noexcept
	{
		return _raw;
	}

	Span<std::byte> Image2D::GetMutableData() noexcept
	{
		return _raw;
	}

	Span<uint8_t> Image2D::AsG8()
	{
		ZEN_EXPECTS(_format == RawImageFormat::G8);
		return { reinterpret_cast<uint8_t*>(_raw.data()), _raw.size() };
	}

	Span<const uint8_t> Image2D::AsG8() const
	{
		ZEN_EXPECTS(_format == RawImageFormat::G8);
		return { reinterpret_cast<const uint8_t*>(_raw.data()), _raw.size() };
	}

	Span<uint16_t> Image2D::AsG16()
	{
		ZEN_EXPECTS(_format == RawImageFormat::G16);
		return { reinterpret_cast<uint16_t*>(_raw.data()), _raw.size() / sizeof(uint16_t) };
	}

	Span<const uint16_t> Image2D::AsG16() const
	{
		ZEN_EXPECTS(_format == RawImageFormat::G16);
		return { reinterpret_cast<const uint16_t*>(_raw.data()), _raw.size() / sizeof(uint16_t) };
	}

	Span<Color> Image2D::AsRgba8()
	{
		ZEN_EXPECTS(_format == RawImageFormat::Rgba8);
		return { reinterpret_cast<Color*>(_raw.data()), _raw.size() / sizeof(Color) };
	}

	Span<const Color> Image2D::AsRgba8() const
	{
		ZEN_EXPECTS(_format == RawImageFormat::Rgba8);
		return { reinterpret_cast<const Color*>(_raw.data()), _raw.size() / sizeof(Color) };
	}

	Span<LinearColor> Image2D::AsRgba32f()
	{
		ZEN_EXPECTS(_format == RawImageFormat::Rgba32f);
		return { reinterpret_cast<LinearColor*>(_raw.data()), _raw.size() / sizeof(LinearColor) };
	}

	Span<const LinearColor> Image2D::AsRgba32f() const
	{
		ZEN_EXPECTS(_format == RawImageFormat::Rgba32f);
		return { reinterpret_cast<const LinearColor*>(_raw.data()), _raw.size() / sizeof(LinearColor) };
	}
}

// Debug(DLL)構成で cross-module の new/delete を Core のエンジンアロケータへ集約する(全 DLL 必須。
// 未定義だと この DLL が CRT ヒープで確保した std::vector 等を呼び出し側が zen::Memory で解放して落ちる)。
#include <ZnCore/Memory/Memory.h>
#if defined(ZEN_IMAGE_EXPORTS)
ZEN_IMPLEMENT_MODULE_MEMORY_OVERRIDES()
#endif

// 静的リンクアンカー(ビルドシステムが /INCLUDE で参照する。詳細は ModuleBoilerplate.h)。
#include <ZnCore/Modules/ModuleBoilerplate.h>
ZEN_MODULE_BOILERPLATE(Image)
