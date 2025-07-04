#pragma once
#include "IFileProvider.h"

namespace zen
{
    class PhysicalFileProvider : public IFileProvider
    {
    public:
        IFileHandle* OpenRead(const char8_t* path) override;
        bool FileExists(StringView path) const override;
        bool CreateDirectory(StringView path) override;
        bool DirectoryExists(StringView path) const override;
    };
}