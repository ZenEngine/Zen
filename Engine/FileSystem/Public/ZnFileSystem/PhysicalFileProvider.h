#pragma once
#include "IFileProvider.h"

namespace zen
{
    class PhysicalFileProvider : public IFileProvider
    {
    public:
        IFileHandle* OpenRead(PathView path) override;
        bool FileExists(PathView path) const override;
        bool CreateDirectory(PathView path) override;
        bool DirectoryExists(PathView path) const override;
    };
}