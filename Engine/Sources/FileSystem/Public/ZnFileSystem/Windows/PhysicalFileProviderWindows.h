#pragma once
#include "ZnFileSystem/PhysicalFileProvider.h"

namespace zen
{
    class PhysicalFileProviderWindows final : public PhysicalFileProvider
    {
    public:
        std::unique_ptr<IFileHandle> OpenRead(const char8_t* path) override;
        std::unique_ptr<IFileHandle> OpenWrite(const char8_t* path) override;
        bool FileExists(const char8_t* path) const override;
        bool MakeDirectory(const char8_t* path) override;
        bool DirectoryExists(const char8_t* path) const override;
        bool RenameFile(const char8_t* from, const char8_t* to) override;
    };
}
