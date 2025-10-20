#include <ZnImage/ImageUtils.h>
#include <ZnMinimalCore/Misc/FileHelper.h>
#include <ZnImage/Image.h>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"
int main()
{
	using namespace zen;
	std::vector<std::byte> compressedData{};
	if (FileHelper::ReadAllBytes(u8"E:/Zen/Engine/Image/Tests/Images/Tga/utc32.tga", compressedData))
	{
		Image img{};
		ImageUtils::DecompressImage(compressedData, ImageFormat::Tga, img);

		stbi_write_png("utc32.png", img.GetWidth(), img.GetHeight(), 4, (void*)img.raw.data(), 0);
	}

	return 0;
}