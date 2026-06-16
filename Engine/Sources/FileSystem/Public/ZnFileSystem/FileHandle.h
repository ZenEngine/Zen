#pragma once
#include <span>
#include <cstdint>

namespace zen
{
    /**
     * @brief 開いたファイルを操作するのインターフェース。
     */
    class IFileHandle
    {
    public:
		virtual ~IFileHandle() = default;
        virtual bool Seek(int64_t position) = 0;
        virtual bool ReadExactly(std::span<std::byte> buffer) = 0;
        virtual bool Write(std::span<const std::byte> buffer) = 0;
        virtual bool Flush() = 0;
        virtual int64_t Size() const = 0;
    };
}
