#pragma once
#include <ZnMinimalCore/StringView.h>
#include <memory>

namespace zen
{
    class IFileHandle;

    class IFileProvider
    {
    public:
        virtual std::unique_ptr<IFileHandle> OpenRead(const char8_t* path) = 0;
        virtual bool FileExists(const char8_t* path) const = 0;
        virtual bool CreateDirectory(const char8_t* path) = 0;
        virtual bool DirectoryExists(const char8_t* path) const = 0;

        static IFileProvider& GetPhysicalProvider();
    };
}