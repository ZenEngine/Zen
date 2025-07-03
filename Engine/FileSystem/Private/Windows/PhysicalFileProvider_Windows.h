#pragma once
#include "ZnFileSystem/PhysicalFileProvider.h"

namespace zen
{
    class PhysicalFileProvider_Windows final : PhysicalFileProvider
    {
    public:
        IFileHandle* OpenRead(StringView path);
    };
}