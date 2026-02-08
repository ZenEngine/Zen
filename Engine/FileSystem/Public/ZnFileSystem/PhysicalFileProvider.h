#pragma once
#include "IFileProvider.h"

namespace zen
{
    class PhysicalFileProvider : public IFileProvider
    {
    public:
        std::unique_ptr<IFileHandle> OpenRead(const char8_t* path) override;
        bool FileExists(const char8_t* path) const override;
        bool CreateDirectory(const char8_t* path) override;
        bool DirectoryExists(const char8_t* path) const override;
    };
}