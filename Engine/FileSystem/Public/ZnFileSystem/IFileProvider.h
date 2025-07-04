#pragma once
#include <ZnMinimalCore/StringView.h>

namespace zen
{
    class IFileHandle;

    class IFileProvider
    {
    public:
        virtual IFileHandle* OpenRead(const char8_t* path) = 0;
        virtual bool FileExists(StringView path) const = 0;
        virtual bool CreateDirectory(StringView path) = 0;
        virtual bool DirectoryExists(StringView path) const = 0;

        static IFileProvider& GetPhysicalProvider();
    };
}