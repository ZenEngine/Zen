#pragma once
#include <ZnCore/Duration.h>
#include <cstdint>
#include <ctime>

namespace zen
{
	/**
	* 単調増加クロック(Linux)。CLOCK_MONOTONIC を使う。Windows 版 WindowsInstant と対。
	* ティックはナノ秒。経過時間の計測専用(壁時計には DateTime を使う)。
	*/
	class LinuxInstant final
	{
	public:
		LinuxInstant() = default;

		static LinuxInstant Now()
		{
			timespec ts{};
			::clock_gettime(CLOCK_MONOTONIC, &ts);
			const int64_t nanos{ static_cast<int64_t>(ts.tv_sec) * 1'000'000'000LL + ts.tv_nsec };
			return LinuxInstant{ nanos };
		}

		[[nodiscard]] Duration Elapsed() const
		{
			return LinuxInstant::Now().DurationSince(*this);
		}

		[[nodiscard]] Duration DurationSince(LinuxInstant earlier) const noexcept
		{
			const int64_t deltaTicks{ _ticks - earlier._ticks };
			if (deltaTicks <= 0) { return Duration{ 0, 0 }; }
			const uint32_t secs{ static_cast<uint32_t>(deltaTicks / Frequency()) };
			const uint32_t nanos{ static_cast<uint32_t>((deltaTicks % Frequency()) * 1'000'000'000LL / Frequency()) };
			return Duration{ secs, nanos };
		}

		[[nodiscard]] double ElapsedAsSeconds() const
		{
			return static_cast<double>(ElapsedAsTicks()) * InvFrequency();
		}

		[[nodiscard]] int64_t ElapsedAsTicks() const
		{
			return LinuxInstant::Now()._ticks - _ticks;
		}

		[[nodiscard]] LinuxInstant operator+(Duration duration) const noexcept
		{
			const int64_t secsTicks{ static_cast<int64_t>(duration.AsSecs()) * Frequency() };
			const int64_t nanosTicks{ static_cast<int64_t>(duration.AsSubsecsNanos()) * Frequency() / 1'000'000'000LL };
			return LinuxInstant{ _ticks + secsTicks + nanosTicks };
		}

		auto operator<=>(const LinuxInstant&) const = default;

	private:
		explicit LinuxInstant(int64_t ticks)
			: _ticks{ ticks }
		{
		}

		// ティックはナノ秒なので周波数は 1e9 固定。
		static constexpr int64_t Frequency() noexcept { return 1'000'000'000LL; }
		static double InvFrequency()
		{
			static const double invFreq = 1.0 / static_cast<double>(Frequency());
			return invFreq;
		}

		int64_t _ticks{};
	};

	using PlatformInstant = LinuxInstant;
}
