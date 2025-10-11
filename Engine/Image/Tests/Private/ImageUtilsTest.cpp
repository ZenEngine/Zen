#include <ZnImage/ImageUtils.h>
#include <ZnMinimalCore/Misc/FileHelper.h>
#include <ZnImage/Image.h>

int main()
{
	using namespace zen;
	std::vector<std::byte> compressedData{};
	if (FileHelper::ReadAllBytes(u8"E:/Zen/Engine/Image/Tests/Images/Tga/utc32.tga", compressedData))
	{
		Image img{};
		ImageUtils::DecompressImage(compressedData, ImageFormat::Tga, img);
	}

	return 0;
}