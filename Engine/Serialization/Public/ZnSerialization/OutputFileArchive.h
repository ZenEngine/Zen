#pragma once
#include "Archive.h"
#include <vector>

namespace zen
{
    class IFileHandle
    {
    public:

    };

    class OutputFileArchive : public Archive
    {
    public:
        OutputFileArchive(std::size_t size = 4096)
        {

        }

        void Serialize(std::span<std::byte> buffer) override
        {
            // バッファよりも書き込みたい量がそもそも大きい場合。
            if (buffer.size() >= _buffer.size())
            {
                // バッファをフラッシュ。直接バッファリングせずに書き込む。
            }
            else
            {
                
            }
        }
    private:
        std::size_t GetRemainingBufferSpace()
        {
            return _bufferSize - _buffer.size();
        }

        std::vector<std::byte> _buffer{};
        std::size_t _bufferSize{};
    };
}