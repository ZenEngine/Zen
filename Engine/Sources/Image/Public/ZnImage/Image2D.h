#pragma once

#include <ZnImage/ImageApi.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Color.h>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace zen
{
	enum class RawImageFormat : uint8_t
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

	[[nodiscard]] ZNIMAGE_API uint32_t BytesPerPixel(RawImageFormat format) noexcept;
	[[nodiscard]] ZNIMAGE_API uint32_t CalcMipExtent(uint32_t baseExtent, uint32_t mipIndex) noexcept;
	[[nodiscard]] ZNIMAGE_API size_t CalcImageDataSize(
		uint32_t width,
		uint32_t height,
		RawImageFormat format) noexcept;

	class ZNIMAGE_API ImageView2D final
	{
	public:
		ImageView2D() = default;
		ImageView2D(
			int32_t width,
			int32_t height,
			RawImageFormat format,
			GammaSpace gammaSpace,
			const std::byte* rawData,
			size_t rawDataSize) noexcept;

		[[nodiscard]] int32_t GetWidth() const noexcept { return _width; }
		[[nodiscard]] int32_t GetHeight() const noexcept { return _height; }
		[[nodiscard]] RawImageFormat GetImageFormat() const noexcept { return _format; }
		[[nodiscard]] GammaSpace GetGammaSpace() const noexcept { return _gammaSpace; }
		[[nodiscard]] const std::byte* GetData() const noexcept { return _rawData; }
		[[nodiscard]] size_t GetSize() const noexcept { return _rawDataSize; }
		[[nodiscard]] bool IsEmpty() const noexcept { return _rawData == nullptr || _rawDataSize == 0; }

		[[nodiscard]] Span<const uint8_t> AsG8() const;
		[[nodiscard]] Span<const uint16_t> AsG16() const;
		[[nodiscard]] Span<const Color> AsRgba8() const;
		[[nodiscard]] Span<const LinearColor> AsRgba32f() const;

		[[nodiscard]] const Color& GetRgba8Pixel(int32_t x, int32_t y) const;
		[[nodiscard]] const LinearColor& GetRgba32fPixel(int32_t x, int32_t y) const;

	private:
		int32_t _width{};
		int32_t _height{};
		RawImageFormat _format{ RawImageFormat::Rgba8 };
		GammaSpace _gammaSpace{ GammaSpace::Srgb };
		const std::byte* _rawData{};
		size_t _rawDataSize{};
	};

	class ZNIMAGE_API Image2D final
	{
	public:
		Image2D() = default;
		~Image2D();
		Image2D(const Image2D&);
		Image2D(Image2D&&) noexcept;
		Image2D& operator=(const Image2D&);
		Image2D& operator=(Image2D&&) noexcept;

		Image2D(int32_t width, int32_t height, RawImageFormat format);

		[[nodiscard]] int32_t GetWidth() const noexcept { return _width; }
		[[nodiscard]] int32_t GetHeight() const noexcept { return _height; }
		[[nodiscard]] RawImageFormat GetImageFormat() const noexcept { return _format; }
		[[nodiscard]] GammaSpace GetGammaSpace() const noexcept { return _gammaSpace; }
		void SetGammaSpace(GammaSpace gammaSpace) noexcept { _gammaSpace = gammaSpace; }

		[[nodiscard]] bool IsEmpty() const noexcept { return _raw.empty(); }
		[[nodiscard]] ImageView2D GetView() const noexcept;
		[[nodiscard]] Span<const std::byte> GetData() const noexcept;
		[[nodiscard]] Span<std::byte> GetMutableData() noexcept;

		[[nodiscard]] Span<uint8_t> AsG8();
		[[nodiscard]] Span<const uint8_t> AsG8() const;
		[[nodiscard]] Span<uint16_t> AsG16();
		[[nodiscard]] Span<const uint16_t> AsG16() const;
		[[nodiscard]] Span<Color> AsRgba8();
		[[nodiscard]] Span<const Color> AsRgba8() const;
		[[nodiscard]] Span<LinearColor> AsRgba32f();
		[[nodiscard]] Span<const LinearColor> AsRgba32f() const;

	private:
		std::vector<std::byte> _raw{};
		int32_t _width{};
		int32_t _height{};
		RawImageFormat _format{ RawImageFormat::Rgba8 };
		GammaSpace _gammaSpace{ GammaSpace::Srgb };
	};
}
