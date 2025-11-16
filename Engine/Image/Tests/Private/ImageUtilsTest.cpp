#include <ZnImage/ImageUtils.h>
#include <ZnMinimalCore/Misc/FileHelper.h>
#include <ZnImage/Image.h>
#include <ZnImage/Dds.h>

#include <ZnTextureCompressorDxt/TextureCompressorDxt.h>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

namespace zen
{
	class ImageFilterKernel2D
	{
	public:

		static ImageFilterKernel2D MakeBoxFilter(uint32_t tableSize1D)
		{
			ImageFilterKernel2D result{};
			if (tableSize1D == 2)
			{
				// average: 1 / 4 = 0.25
				result._kernelWeights1d[0] = result._kernelWeights1d[1] = 0.5f;
				result._kernelWeights[0] = result._kernelWeights[1] = result._kernelWeights[2] = result._kernelWeights[3] = 0.25f;
				return result;
			}

			return result;
		}

		float Get1D(uint32_t x) const
		{
			return _kernelWeights1d[x];
		}

	private:
		inline static constexpr uint32_t MaxKernelSize{ 12 };
		float _kernelWeights[MaxKernelSize * MaxKernelSize]{};
		float _kernelWeights1d[MaxKernelSize]{};
	};

	static void GenerateMips(
		const Image& sourceImage, 
		std::vector<Image>& outMapImages,
		uint32_t maxMipmapCount)
	{
		if (maxMipmapCount == 0)
		{
			return;
		}

		if (sourceImage.GetImageFormat() == RawImageFormat::Rgba32f && sourceImage.GetGammaSpace() == GammaSpace::Linear)
		{
			return;
		}

		//ImageFilterKernel2D imageKernel{ ImageFilterKernel2D::MakeBoxFilter(2) };
		//ImageUtils::CalcNumMipmaps(sourceImage.GetWidth(), sourceImage.GetHeight(), 1, false);
	}
}



int main()
{
	using namespace zen;

	// TopLeftなどの全パターン
#if 1
	std::vector<std::byte> compressedData{};
	if (FileHelper::ReadAllBytes(u8"E:/Zen/Engine/Image/Tests/Images/Tga/ctc24.tga", compressedData))
	{
		Image img{};
		ImageUtils::DecompressImage(compressedData, ImageFormat::Tga, img);

		stbi_write_png("ctc24.png", img.GetWidth(), img.GetHeight(), 4, (void*)img.raw.data(), 0);

		//std::vector<std::byte> ddsData{};
		//DdsImage* image{ DdsImage::CreateImage2D(img.GetWidth(), img.GetHeight(), 1, DdsDxgiFormat::DXGI_FORMAT_B8G8R8A8_UNORM) };
		//image->FillMip(img, 0);
		//image->WriteTo(ddsData);
		//delete image;
		////std::vector<Image> mips{};
		////GenerateMips(img, mips, 5);

		//TextureCompressorNvtt compressor{};
		//compressor.CompressImage(img);
		//FileHelper::WriteAllBytes(u8"aaa.dds", ddsData);
	}
#endif
	return 0;
}