#pragma once
#include "ZnFileSystem/PhysicalFileProvider.h"

namespace zen
{
    class PhysicalFileProviderWindows final : public PhysicalFileProvider
    {
    public:
        IFileHandle* OpenRead(const char8_t* path);
    };
}