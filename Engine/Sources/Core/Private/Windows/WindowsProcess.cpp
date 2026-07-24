#include <ZnCore/Duration.h>
#include <ZnCore/Misc/Path.h>
#include <ZnCore/Windows/WindowsProcess.h>
#include <ZnCore/Strings/StringCast.h>

#include <Windows.h>
#include <cstdint>
#include <vector>

namespace zen
{
	class WaitableTimer final
	{
	public:
		WaitableTimer() = default;
		WaitableTimer(const WaitableTimer&) = delete;
		WaitableTimer& operator=(const WaitableTimer&) = delete;

		bool Init()
		{
			Deinit();
			_timerHandle = ::CreateWaitableTimerExW(
				nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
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

		void SetTimer(Duration duration)
		{
			LARGE_INTEGER dueTime;
			dueTime.QuadPart = -static_cast<int64_t>(duration.AsNanoSeconds() / 100);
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

	void WindowsProcess::Sleep(Duration duration)
	{
		WaitableTimer waitableTimer{};
		waitableTimer.Init();
		waitableTimer.SetTimer(duration);
		waitableTimer.Wait();
	}

	Path WindowsProcess::ExecutablePath()
	{
		std::vector<wchar_t> buffer(512);
		for (;;)
		{
			const DWORD length{
				::GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size())) };
			if (length == 0)
			{
				return {};
			}
			if (length < buffer.size())
			{
				const TStringCast<char8_t> utf8{ StrCast<char8_t>(std::wstring_view{ buffer.data(), length }) };
				return utf8.IsValid() ? PathOps::Normalize(utf8.View()) : Path{};
			}
			buffer.resize(buffer.size() * 2);
		}
	}

	Path WindowsProcess::ExecutableDirectory()
	{
		return PathOps::Parent(ExecutablePath());
	}
}
