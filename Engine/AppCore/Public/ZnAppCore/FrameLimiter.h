#pragma once
#include <chrono>
#include <cstdint>

namespace zen
{
    // Based on amethyst
    // @third party code - BEGIN amethyst
    // https://github.com/amethyst/amethyst

    enum class FrameRateLimitStrategy : uint8_t
    {
        Yield
    };

    class FrameRateLimiter final
    {
    public:
        using clock_type = std::chrono::high_resolution_clock;
        FrameRateLimiter(FrameRateLimitStrategy strategy, uint32_t fps);

        void SetRate(FrameRateLimitStrategy strategy, uint32_t fps);

        void Start();
        void Wait();

    private:
        void DoYield();
        clock_type::duration _frameDuration{};
        clock_type::time_point _lastCall{};
        FrameRateLimitStrategy _strategy{};
    };

    inline void FrameRateLimiter::Start()
    {
        _lastCall = clock_type::now();
    }

    // @third party code - End amethyst
}