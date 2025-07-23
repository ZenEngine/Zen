#pragma once
#include <ZnFileSystem/Archive.h>
#include <memory>

namespace zen
{
    class IFileManager
    {
    public:
        static IFileManager& GetInstance();
        virtual ~IFileManager() = default;
        virtual std::unique_ptr<Archive> CreateFileReader(const char8_t* fileName) = 0;
    };
}