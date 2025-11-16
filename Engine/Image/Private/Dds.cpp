#include <ZnImage/Dds.h>
#include <ZnImage/Image.h>

namespace zen
{
	namespace
	{

	}

	void DdsImage::WriteTo(std::vector<std::byte>& output)
	{
		output.clear();
		output.reserve(sizeof(ddsFileSignature) + sizeof(DdsHeader) + sizeof(DdsHeaderDxt10));
		DdsHeader header
		{
			.size = ddsHeaderSize,
			.flags = DdsHeaderFlags::Type::Texture,
			.height = _height,
			.width = _width,
			.pitchOrLinearSize = 0,
			.depth = _depth,
			.mipMapCount = _mipmapCount,
			.ddspf = 
			{ .size = ddsPixelFormatSize, .flags = DdsPixelFormatFlags::FourCC, .rgbBitCount = 0, .redBitMask = 0, .greenBitMask = 0, .blueBitMask = 0, .alphaBitMask = 0 },
			.capsSurfaceFlags = DdsSurfaceFlags::Type::Texture,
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
		const std::byte* signature = reinterpret_cast<const std::byte*>(&ddsFileSignature);
		output.insert(output.end(), signature, signature + sizeof(ddsFileSignature));
		std::byte* headerPtr = reinterpret_cast<std::byte*>(&header);
		output.insert(output.end(), headerPtr, headerPtr + sizeof(DdsHeader));
		std::byte* dxtHeader10Ptr = reinterpret_cast<std::byte*>(&dxtHeader10);
		output.insert(output.end(), dxtHeader10Ptr, dxtHeader10Ptr + sizeof(DdsHeaderDxt10));
		// ミップをコピー
		for (const DdsMipmapView& mip : _mips)
		{
			// @TODO
			//output.append_range(std::span<std::byte>(mip.data, mip.dataSizeInBytes));
		}
	}

	void DdsImage::FillMip(const ImageView& imageView, uint32_t mipIndex)
	{
		const DdsMipmapView& mip = _mips[mipIndex];
		::memcpy(mip.data, imageView.GetData(), mip.dataSizeInBytes);
	}

	DdsImage* zen::DdsImage::CreateImage2D(uint32_t width, uint32_t height, uint32_t mipmapCount, DdsDxgiFormat dxgiFormat)
	{
		DdsImage* ddsImage = new DdsImage();
		ddsImage->_width = width;
		ddsImage->_height = height;
		ddsImage->_depth = 1;
		ddsImage->_dxgiFormat = dxgiFormat;
		ddsImage->_mipmapCount = mipmapCount;
		ddsImage->_arraySize = 1;
		return ddsImage;
	}
}