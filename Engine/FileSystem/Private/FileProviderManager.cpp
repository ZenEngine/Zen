#include "ZnFileSystem/FileProviderManager.h"
#include "ZnFileSystem/IFileProvider.h"

namespace zen
{
    IFileProvider& FileProviderManager::GetPhysicalFileProvider()
    {
        return IFileProvider::GetPhysicalProvider();
    }

    FileProviderManager& zen::FileProviderManager::Get()
    {
        static FileProviderManager instance{};
        return instance;
    }
}

