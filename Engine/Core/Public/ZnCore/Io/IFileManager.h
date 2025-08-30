#pragma once
#include "InputFileStream.h"
#include <memory>

namespace zen
{
    class IFileManager
    {
    public:
        static IFileManager& GetInstance();
        virtual ~IFileManager() = default;
        virtual std::unique_ptr<InputFileStream> CreateFileReader(const char8_t* fileName) = 0;
    };
}