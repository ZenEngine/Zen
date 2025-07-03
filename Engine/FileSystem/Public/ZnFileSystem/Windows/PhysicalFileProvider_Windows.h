#pragma once
#include "ZnFileSystem/PhysicalFileProvider.h"

namespace zen
{
    class PhysicalFileProvider_Windows final : public PhysicalFileProvider
    {
    public:
        IFileHandle* OpenRead(StringView path);
    };
}