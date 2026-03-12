#include <ZnAppCore/FrameLimiter.h>
#include <ZnMinimalCore/PlatformProcess.h>
#include <ZnMinimalCore/AssertionMacros.h>

namespace zen
{
    FrameRateLimiter::FrameRateLimiter(const uint32_t maxFps)
        : _maxFps{ maxFps }
    {
    }

    void FrameRateLimiter::SetRate(const uint32_t maxFps)
    {
        _maxFps = maxFps;
    }

    void FrameRateLimiter::Wait()
    {
        const double deltaRealTime{ _lastCall.ElapsedAsSeconds() };
        const double waitTime{ 1.0f / _maxFps - deltaRealTime };

        PlatformInstant target{ _lastCall + Duration::FromNanoseconds(static_cast<uint64_t>(waitTime * 1'000'000'000)) };

        for (;;)
        {
            const double remainingSeconds{ target.ElapsedAsSeconds() };

            constexpr double tolerance{ 0.00102 };
            double ticks{ remainingSeconds - tolerance };

            if (ticks <= 0.0)
            {
                break;
            }

            if (ticks > 0.00095)
            {
                ticks = 0.00095;
            }
            PlatformProcess::Sleep(ticks);
        }

        while (PlatformInstant::Now() < target)
        {
            ::YieldProcessor();
        }
    }
}