#include <ZnMinimalCore/Windows/WindowsProcess.h>
#include <chrono>
#include <Windows.h>

namespace zen
{
    class WaitableTimer final
    {
    public:
        WaitableTimer() = default;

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

    void WindowsProcess::Sleep(float seconds)
    {
        WaitableTimer waitableTimer{};
        waitableTimer.Init();
        //waitableTimer.SetTimer();
        waitableTimer.Wait();
    }
}