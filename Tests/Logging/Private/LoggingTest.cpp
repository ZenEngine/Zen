#include "ZnFileSystem/FileProviderManager.h"
#include "ZnFileSystem/IFileProvider.h"
#include "ZnFileSystem/FileHandle.h"
#include <gtest/gtest.h>
#include <Windows.h>
#include <memory>

TEST(SampleTest, BasicAssertions)
{

    using namespace zen;

    IFileProvider& a = FileProviderManager::Get().GetPhysicalFileProvider();
    PathView p(L"E:/MyProject4/Content/StarterContent/Textures/T_Brick_Clay_Beveled_M.uasset");
    std::unique_ptr<IFileHandle> handle{ a.OpenRead(p) };
    std::vector<std::byte> buff{};
    handle->Read(buff);
    EXPECT_EQ(1 + 1, 2);
}

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}