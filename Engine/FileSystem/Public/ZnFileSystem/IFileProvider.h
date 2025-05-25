#pragma once
#include "PathView.h"

namespace zen
{
    class IFileHandle;

    class IFileProvider
    {
    public:
        virtual IFileHandle* OpenRead(PathView path) = 0;
        virtual bool FileExists(PathView path) const = 0;
        virtual bool CreateDirectory(PathView path) = 0;
        virtual bool DirectoryExists(PathView path) const = 0;

        static IFileProvider& GetPhysicalProvider();
    };
}