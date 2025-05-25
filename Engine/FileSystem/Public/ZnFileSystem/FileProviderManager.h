#pragma once

namespace zen
{
    class IFileProvider;

    class FileProviderManager
    {
    public:
        virtual ~FileProviderManager() = default;

        IFileProvider& GetPhysicalFileProvider();

        static FileProviderManager& Get();
    };
}