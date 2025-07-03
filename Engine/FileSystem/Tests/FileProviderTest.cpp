#include <ZnMinimalCore/Platform/PlatformEnviroment.h>
#include <ZnFileSystem/IFileProvider.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/PathHelper.h>
#include <gtest/gtest.h>

TEST(FileProviderTest, Constructor)
{
    zen::PlatformEnviroment::GetBaseDir();
    //zen::IFileProvider& provider{ zen::FileProviderManager::Get().GetPhysicalFileProvider() };
    //auto b = provider.FileExists(u8"D:/Zen/TestData/test.jpg");
    //std::unique_ptr<zen::IFileHandle> fileHandle{ provider.OpenRead(u8"D:/Zen/TestData/test.jpg") };
    //EXPECT_NE(fileHandle, nullptr);
    //std::vector<std::byte> buff{};
    //fileHandle->ReadExactly(buff);
}