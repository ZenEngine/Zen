#pragma once
#include "ZnFileSystem/PhysicalFileProvider.h"

namespace zen
{
    class PhysicalFileProvider_Windows final : PhysicalFileProvider
    {
    public:
        IFileHandle* OpenRead(const char8_t* path);
    };
}