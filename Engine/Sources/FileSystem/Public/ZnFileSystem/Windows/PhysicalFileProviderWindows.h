#pragma once
#include "ZnFileSystem/PhysicalFileProvider.h"

namespace zen
{
    class PhysicalFileProviderWindows final : public PhysicalFileProvider
    {
    public:
        std::unique_ptr<IFileHandle> OpenRead(const char8_t* path) override;
        std::unique_ptr<IFileHandle> OpenWrite(const char8_t* path) override;
    };
}