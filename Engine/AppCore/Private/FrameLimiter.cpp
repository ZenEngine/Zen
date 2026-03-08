#include <ZnAppCore/FrameLimiter.h>
#include <ZnMinimalCore/AssertionMacros.h>
#include <thread>

#include <Windows.h>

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
        // The perfect Sleep() function
        // @see https://blog.bearcats.nl/perfect-sleep-function/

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
        while (clock_type::now() - _lastCall < _frameDuration)
        {
            std::this_thread::yield();
        }
    }

    class WaitableTimer final
    {
    public:
		// Noncopyable
        WaitableTimer(const WaitableTimer&) = delete;
        WaitableTimer& operator=(const WaitableTimer&) = delete;

        bool Init()
        {
            Deinit();

            _timerHandle = ::CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
			return _timerHandle != nullptr;
        }

        void Deinit()
        {
            if (_timerHandle != nullptr)
            {
                ::CloseHandle(_timerHandle);
                _timerHandle = nullptr;
            }
        }

        void SetTimer(const std::chrono::nanoseconds& duration)
        {
            LARGE_INTEGER dueTime;
            dueTime.QuadPart = -duration.count();
            ::SetWaitableTimer(_timerHandle, &dueTime, 0, nullptr, nullptr, false);
		}

        void Wait()
        {
            ::WaitForSingleObject(_timerHandle, INFINITE);
        }

        ~WaitableTimer()
        {
            Deinit();
        }

    private:
		HANDLE _timerHandle{ nullptr };
    };

    // @third party code - End amethyst
}