#include <gtest/gtest.h>
#include <ZnCore/Io/IFileManager.h>
#include <memory_resource>

class Texture2D
{
	//TexturePlatformData* platformData;
};

class TexturePlatformData
{
	/// テクスチャの幅。
	int32_t width;
	/// テクスチャの高さ
	int32_t height;
	int32_t depthOrSlice;
};


TEST(FileTest, IsEmptyInitially) 
{

	using namespace zen;
	IFileManager& fileManager = IFileManager::GetInstance();
	std::unique_ptr<InputFileStream> archive = fileManager.CreateFileReader(u8"E:\\MyProject4\\Content\\StarterContent\\Textures\\T_Brick_Clay_Old_N.uasset");
	uint32_t v{};
	//*archive << v;
}