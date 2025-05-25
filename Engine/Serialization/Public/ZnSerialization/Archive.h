#pragma once
#include <span>
#include <cstddef>

namespace zen
{
    class Archive
    {
    public:
        virtual void Serialize(std::span<std::byte> buffer)
        {
            ::memset(buffer.data(), 0, buffer.size());
        }

        virtual void Flush()
        {
        }
    };
}