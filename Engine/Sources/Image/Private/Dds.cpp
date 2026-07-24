#include <ZnCore/Containers/Span.h>
#include <ZnImage/Dds.h>

#include <ZnImage/Image2D.h>
#include <ZnCore/AssertionMacros.h>
#include <algorithm>
#include <cstdint>
#include <cstddef>
#include <cstring>

namespace zen
{
	namespace
	{
		[[nodiscard]] uint32_t DdsBytesPerPixel(DdsDxgiFormat format) noexcept
		{
			switch (format)
			{
			case DdsDxgiFormat::DXGI_FORMAT_R8G8B8A8_UNORM:
			case DdsDxgiFormat::DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
			case DdsDxgiFormat::DXGI_FORMAT_B8G8R8A8_UNORM:
			case DdsDxgiFormat::DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
				return 4;
			case DdsDxgiFormat::DXGI_FORMAT_R16G16B16A16_FLOAT:
			case DdsDxgiFormat::DXGI_FORMAT_R16G16B16A16_UNORM:
				return 8;
			case DdsDxgiFormat::DXGI_FORMAT_R32G32B32A32_FLOAT:
				return 16;
			default:
				return 0;
			}
		}

		[[nodiscard]] uint32_t DdsMipExtent(uint32_t value, uint32_t mipIndex) noexcept
		{
			return (std::max)(1u, value >> mipIndex);
		}
	}

	DdsImage::~DdsImage() = default;

	DdsImage::DdsImage(DdsImage&&) noexcept = default;

	DdsImage& DdsImage::operator=(DdsImage&&) noexcept = default;

	size_t DdsImage::GetSerializedSize() const noexcept
	{
		return sizeof(ddsFileSignature) + sizeof(DdsHeader) + sizeof(DdsHeaderDxt10) + _data.size();
	}

	bool DdsImage::WriteTo(Span<std::byte> output) const
	{
		if (output.size() < GetSerializedSize())
		{
			return false;
		}

		size_t writeOffset{};
		DdsHeader header
		{
			.size = ddsHeaderSize,
			.flags = DdsHeaderFlags::Type::Texture
				| (_mipmapCount > 1 ? DdsHeaderFlags::Type::Mipmap : 0u),
			.height = _height,
			.width = _width,
			.pitchOrLinearSize = 0,
			.depth = _depth,
			.mipMapCount = _mipmapCount,
			.ddspf =
			{
				.size = ddsPixelFormatSize,
				.flags = DdsPixelFormatFlags::FourCC,
				.fourCC = DdsMakeFourCc('D', 'X', '1', '0'),
				.rgbBitCount = 0,
				.redBitMask = 0,
				.greenBitMask = 0,
				.blueBitMask = 0,
				.alphaBitMask = 0
			},
			.capsSurfaceFlags = DdsSurfaceFlags::Type::Texture
				| (_mipmapCount > 1 ? DdsSurfaceFlags::Type::Mipmap : 0u),
			.caps2CubemapFlags = 0
		};

		DdsHeaderDxt10 dxtHeader10
		{
			.dxgiFormat = _dxgiFormat,
			.resourceDimension = static_cast<uint32_t>(DdsD3d10ResourceDimension::Texture2D),
			.miscFlag = 0,
			.arraySize = _arraySize,
			.alphaMode = static_cast<uint32_t>(DdsAlphaMode::Unknown)
		};

		const auto writeBytes = [&](const void* source, size_t size)
		{
			std::memcpy(output.data() + writeOffset, source, size);
			writeOffset += size;
		};

		writeBytes(&ddsFileSignature, sizeof(ddsFileSignature));
		writeBytes(&header, sizeof(header));
		writeBytes(&dxtHeader10, sizeof(dxtHeader10));
		writeBytes(_data.data(), _data.size());
		return true;
	}

	void DdsImage::FillMip(ImageView2D imageView, uint32_t mipIndex)
	{
		ZEN_EXPECTS(mipIndex < _mips.size());

		const DdsMipmapView& mip{ _mips[mipIndex] };
		ZEN_EXPECTS(imageView.GetSize() == mip.dataSizeInBytes);
		ZEN_EXPECTS(mip.dataOffset + mip.dataSizeInBytes <= _data.size());

		std::memcpy(_data.data() + mip.dataOffset, imageView.GetData(), mip.dataSizeInBytes);
	}

	DdsImage DdsImage::CreateImage2D(
		uint32_t width,
		uint32_t height,
		uint32_t mipmapCount,
		DdsDxgiFormat dxgiFormat)
	{
		ZEN_EXPECTS(width > 0);
		ZEN_EXPECTS(height > 0);
		ZEN_EXPECTS(mipmapCount > 0);

		const uint32_t bytesPerPixel{ DdsBytesPerPixel(dxgiFormat) };
		ZEN_EXPECTS(bytesPerPixel > 0);

		DdsImage ddsImage{};
		ddsImage._width = width;
		ddsImage._height = height;
		ddsImage._depth = 1;
		ddsImage._dxgiFormat = dxgiFormat;
		ddsImage._mipmapCount = mipmapCount;
		ddsImage._arraySize = 1;

		size_t dataSize{};
		ddsImage._mips.reserve(mipmapCount);
		for (uint32_t mipIndex{}; mipIndex < mipmapCount; ++mipIndex)
		{
			const uint32_t mipWidth{ DdsMipExtent(width, mipIndex) };
			const uint32_t mipHeight{ DdsMipExtent(height, mipIndex) };
			const size_t mipSize{
				static_cast<size_t>(mipWidth)
				* static_cast<size_t>(mipHeight)
				* static_cast<size_t>(bytesPerPixel)
			};

			ddsImage._mips.push_back(DdsMipmapView{
				.dataOffset = dataSize,
				.dataSizeInBytes = mipSize
			});
			dataSize += mipSize;
		}

		ddsImage._data.resize(dataSize);
		return ddsImage;
	}
}
