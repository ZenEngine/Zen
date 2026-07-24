#include <ZnCore/Windows/WindowsProcess.h>
#include <ZnAppCore/FrameLimiter.h>
#include <ZnCore/Hal/PlatformProcess.h>
#include <ZnCore/AssertionMacros.h>
#include <cstdint>
#include <optional>


namespace zen
{
    FrameRateLimiter::FrameRateLimiter(const uint32_t maxFps)
    {
        SetRate(maxFps);
    }

    void FrameRateLimiter::SetRate(const uint32_t maxFps)
    {
        _maxFps = maxFps;
        // 0 = 無制限。フレーム長を 0 に戻さないと、前の設定値で待ち続けて解除できない。
        _frameSeconds = maxFps > 0 ? Duration::FromSeconds(1.0 / maxFps) : Duration{ 0, 0 };
    }

    void FrameRateLimiter::Wait()
    {
        // https://blog.bearcats.nl/perfect-sleep-function/
        const Duration deltaRealTime{ _lastCall.Elapsed() };
        const Duration waitTime{ _frameSeconds.SaturatingSub(deltaRealTime) };

        PlatformInstant target{ _lastCall + waitTime };

        const Duration tolerance{ Duration::FromNanoSeconds(1'020'000) };
        const Duration maxTicks{ Duration::FromNanoSeconds(9'500'000) };
        for (;;)
        {
            const Duration remaining{ target.DurationSince(PlatformInstant::Now()) };
            std::optional<Duration> ticks{ remaining.CheckedSub(tolerance) };

            if (!ticks.has_value())
            {
                break;
            }

            if (ticks.value() > maxTicks)
            {
                ticks = maxTicks;
            }
            PlatformProcess::Sleep(ticks.value());
        }

        while (PlatformInstant::Now() < target)
        {
            PlatformProcess::SpinLoop();
        }
    }
}