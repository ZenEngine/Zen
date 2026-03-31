#pragma once
#include <ZnMinimalCore/PlatformInstant.h>
#include <chrono>
#include <cstdint>

namespace zen
{
    class FrameRateLimiter final
    {
    public:
        explicit FrameRateLimiter(uint32_t maxFps);

        void SetRate(uint32_t maxFps);

        void Start();
        void Wait();

    private:
        uint32_t _maxFps{};
        /// 1フレームにかかる秒数。
        Duration _frameSeconds{ 0, 0 };
        PlatformInstant _lastCall{};
    };

    inline void FrameRateLimiter::Start()
    {  
        _lastCall = PlatformInstant::Now();
    }
}