#pragma once
#include <ZnCore/Containers/Span.h>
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
        virtual bool ReadExactly(zen::Span<std::byte> buffer) = 0;
        virtual bool Write(zen::Span<const std::byte> buffer) = 0;
        virtual bool Flush() = 0;
        virtual int64_t Size() const = 0;
    };
}
