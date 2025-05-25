#include <ZnLogging/Sinks/BasicFileSink.h>

namespace zen
{
    namespace
    {
        float logFlushIntervalSec = 0.2f;

        inline double GetLogFlushIntervalSec()
        {
            return logFlushIntervalSec;
        }
    }

    void AsyncOutputArchive::Serialize(std::span<std::byte> bytesToWrite)
    {
        if (bytesToWrite.empty())
        {
            return;
        }

        std::lock_guard lock(_bufferPosMutex);

        const std::int32_t endPos{ _bufferEndPos.load(std::memory_order_relaxed) };

        const std::int32_t startPos{ _bufferStartPos.load(std::memory_order_relaxed) };

        const std::int32_t bufferFreeSize = (startPos - endPos - 1 + _buffer.size()) % _buffer.size();

        // 空きスペースより大きなデータを書き込みたい場合、フラッシュする。
        if (bufferFreeSize < bytesToWrite.size())
        {
            FlushBuffer();

            // バッファの空き容量よりも書き込み量が大きい場合、フラッシュする。
            // もしバッファのサイズよりも、大きいデータの書き込みがあった場合、リサイズする。
            if (bytesToWrite.size() >= _buffer.size())
            {
                // resizeUninit
                _buffer.resize(bytesToWrite.size() + 1);
            }
        }

        const std::int32_t bufferSizeToEnd{ static_cast<int32_t>(_buffer.size()) - endPos };
        if (bytesToWrite.size() <= bufferSizeToEnd)
        {
            // 末尾をまたがないパターン。
            ::memcpy(&_buffer[endPos], bytesToWrite.data(), bytesToWrite.size());
        }
        else
        {
            // 末尾をまたぐ
            ::memcpy(&_buffer[endPos], bytesToWrite.data(), bufferSizeToEnd);
            ::memcpy(&_buffer[0], bytesToWrite.data() + bufferSizeToEnd, bytesToWrite.size() - bufferSizeToEnd);
        }

        _bufferEndPos = (endPos + bytesToWrite.size()) % _buffer.size();
        ++_serializeRequestCounter;
    }

    void AsyncOutputArchive::FlushArchiveAndResetTimer()
    {
        _archive.Flush();
        _lastArchiveFlushTime = std::chrono::high_resolution_clock::now();
    }

    void AsyncOutputArchive::Run()
    {
        while (!_stopRequested)
        {
            if (_serializeRequestCounter > 0)
            {
                SerializeBufferToArchive();

            }
            else if (std::chrono::duration<double>(std::chrono::high_resolution_clock::now() - _lastArchiveFlushTime).count() > GetLogFlushIntervalSec())
            {
                FlushArchiveAndResetTimer();
            }
            else
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }
    }
}