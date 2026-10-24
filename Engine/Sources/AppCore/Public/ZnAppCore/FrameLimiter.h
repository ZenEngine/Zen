#pragma once
#include <ZnAppCore/AppCoreApi.h>
#include <ZnCore/Hal/PlatformInstant.h>
#include <cstdint>

namespace zen
{
    class ZNAPPCORE_API FrameRateLimiter final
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