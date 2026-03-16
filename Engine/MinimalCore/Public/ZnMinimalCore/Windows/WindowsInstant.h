#pragma once
#include <ZnMinimalCore/Duration.h>
#include <Windows.h>
#include <cstdint>

namespace zen
{
	class WindowsInstant final 
	{
	public:
		WindowsInstant() = default;

		static WindowsInstant Now()
		{
			// Q.どのような状況で QueryPerformanceFrequency は FALSE を返すか、QueryPerformanceCounter は 0 を返しますか?
			// A. これは、関数に有効なパラメーターを渡す場合、Windows XP 以降を実行するシステムでは発生しません。
			// https://learn.microsoft.com/ja-jp/windows/win32/sysinfo/acquiring-high-resolution-time-stamps
			LARGE_INTEGER performanceCount;
			::QueryPerformanceCounter(&performanceCount);

			return WindowsInstant{ performanceCount.QuadPart };
		}

		[[nodiscard]]
		Duration Elapsed() const
		{
			return WindowsInstant::Now().DurationSince(*this);
		}

		[[nodiscard]]
		Duration DurationSince(WindowsInstant earlier) const noexcept
		{
			const int64_t deltaTicks{ _ticks - earlier._ticks };
			if (deltaTicks <= 0) { return Duration{ 0, 0 }; }
			const uint32_t secs{ static_cast<uint32_t>(deltaTicks / Frequency()) };
			const uint32_t nanos{ static_cast<uint32_t>((deltaTicks % Frequency()) * 1'000'000'000LL / Frequency()) };
			return Duration{ secs, nanos };
		}

		[[nodiscard]]
		double ElapsedAsSeconds() const
		{
			return static_cast<double>(ElapsedAsTicks()) * InvFrequency();
		}

		[[nodiscard]]
		int64_t ElapsedAsTicks() const
		{
			return WindowsInstant::Now()._ticks - _ticks;
		}

		[[nodiscard]] 
		WindowsInstant operator+(Duration duration) const noexcept
		{
			const int64_t secsTicks{ static_cast<int64_t>(duration.AsSecs()) * Frequency() };
			const int64_t nanosTicks{ static_cast<int64_t>(duration.AsSubsecsNanos()) * Frequency() / 1'000'000'000LL };
			return WindowsInstant{ _ticks + secsTicks + nanosTicks };
		}

		auto operator<=>(const WindowsInstant&) const = default;

	private:
		explicit WindowsInstant(int64_t ticks)
			: _ticks{ ticks }
		{
		}

		static double InvFrequency()
		{
			static const double invFreq = 1.0 / Frequency();
			return invFreq;
		}

		static LONGLONG Frequency()
		{
			static LONGLONG freq = []() {
				LARGE_INTEGER f;
				::QueryPerformanceFrequency(&f);
				return f.QuadPart;
				}();
			return freq;
		}

		int64_t _ticks{};
	};

	using PlatformInstant = WindowsInstant;
}