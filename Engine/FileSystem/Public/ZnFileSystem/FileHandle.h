#pragma once
#include <span>

namespace zen
{
    class IFileHandle
    {
    public:
        virtual ~IFileHandle() = default;
        virtual bool Seek(int64_t position) = 0;
        virtual bool ReadExactly(std::span<std::byte> buffer) = 0;
        virtual bool Write(std::span<const std::byte> buffer) = 0;
    };
}