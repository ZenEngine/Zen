#include <ZnAppCore/FrameLimiter.h>
#include <ZnMinimalCore/AssertionMacros.h>
#include <thread>

namespace zen
{
    // Based on amethyst
    // @third party code - BEGIN amethyst
    // https://github.com/amethyst/amethyst

    namespace
    {
        inline std::chrono::nanoseconds GetFrameDuration(const uint32_t fps)
        {
            const std::chrono::duration<float> duration(1.0f / fps);
            return std::chrono::duration_cast<FrameRateLimiter::clock_type::duration>(duration);
        }
    }

    FrameRateLimiter::FrameRateLimiter(const FrameRateLimitStrategy strategy, const uint32_t fps)
        : _strategy{ strategy }
        , _frameDuration{ GetFrameDuration(fps) }
    {
        const std::chrono::duration<float> frameDuration(1.0f / fps);
    }
    void FrameRateLimiter::SetRate(FrameRateLimitStrategy strategy, const uint32_t fps)
    {
        if (fps > 0)
        {
            _strategy = strategy;
            _frameDuration = GetFrameDuration(fps);
        }
    }

    void FrameRateLimiter::Wait()
    {
        switch (_strategy)
        {
        case FrameRateLimitStrategy::Yield:
            DoYield();
            break;
        default:
            break;
        }

        _lastCall = clock_type::now();
    }

    void FrameRateLimiter::DoYield()
    {
        //ZEN_PROFILE_SCOPED_TAG();
        while (clock_type::now() - _lastCall < _frameDuration)
        {
            std::this_thread::yield();
        }
    }

    // @third party code - End amethyst
}