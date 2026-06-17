#include <ZnCore/DateTime.h>

#include <ctime>

namespace zen
{
	namespace
	{
		[[nodiscard]] DateTime FromTm(const std::tm& time, long nanoseconds) noexcept
		{
			return DateTime{
				.year = time.tm_year + 1900,
				.month = static_cast<uint8_t>(time.tm_mon + 1),
				.day = static_cast<uint8_t>(time.tm_mday),
				.hour = static_cast<uint8_t>(time.tm_hour),
				.minute = static_cast<uint8_t>(time.tm_min),
				.second = static_cast<uint8_t>(time.tm_sec),
				.millisecond = static_cast<uint16_t>(nanoseconds / 1'000'000),
			};
		}

		[[nodiscard]] timespec RealtimeNow() noexcept
		{
			timespec ts{};
			::clock_gettime(CLOCK_REALTIME, &ts);
			return ts;
		}
	}

	DateTime DateTime::Now() noexcept
	{
		const timespec ts{ RealtimeNow() };
		std::tm local{};
		::localtime_r(&ts.tv_sec, &local);
		return FromTm(local, ts.tv_nsec);
	}

	DateTime DateTime::UtcNow() noexcept
	{
		const timespec ts{ RealtimeNow() };
		std::tm utc{};
		::gmtime_r(&ts.tv_sec, &utc);
		return FromTm(utc, ts.tv_nsec);
	}
}
