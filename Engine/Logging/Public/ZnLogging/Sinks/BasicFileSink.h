#pragma once
#include "ZnSerialization/Archive.h"
#include <vector>
#include <thread>
#include <mutex>
#include <atomic>
#include <chrono>

namespace zen
{
    class AsyncOutputArchive : public Archive
    {
        static constexpr int bufferSize = 128 * 1024;

    public:
        AsyncOutputArchive(Archive& archive)
            : _archive{ archive }
            , _thread(&AsyncOutputArchive::Run, this)
        {
        }

        ~AsyncOutputArchive()
        {
            _thread.join();
        }

        void Run();

        // [CLIENT THREAD]
        void Serialize(std::span<std::byte> bytesToWrite) override;

        void FlushBuffer()
        {

        }

        void SerializeBufferToArchive()
        {

        }

        void Stop()
        {
            _stopRequested = true;
        }

    private:
        void FlushArchiveAndResetTimer();
        Archive& _archive;
        std::atomic<bool> _stopRequested;
        std::mutex _bufferPosMutex{};
        std::vector<std::byte> _buffer;
        std::thread _thread{};
        std::atomic<int32_t> _bufferStartPos{};
        std::atomic<int32_t> _bufferEndPos{};
        std::atomic<int32_t> _serializeRequestCounter;
        std::chrono::high_resolution_clock::time_point _lastArchiveFlushTime;
    };
}