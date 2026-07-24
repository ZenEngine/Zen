#include <ZnCore/DateTime.h>
#include <ZnCore/Windows/WindowsWrapper.h>
#include <cstdint>

namespace zen
{
	namespace
	{
		[[nodiscard]] DateTime FromSystemTime(const SYSTEMTIME& time) noexcept
		{
			return DateTime{
				.year = static_cast<int32_t>(time.wYear),
				.month = static_cast<uint8_t>(time.wMonth),
				.day = static_cast<uint8_t>(time.wDay),
				.hour = static_cast<uint8_t>(time.wHour),
				.minute = static_cast<uint8_t>(time.wMinute),
				.second = static_cast<uint8_t>(time.wSecond),
				.millisecond = static_cast<uint16_t>(time.wMilliseconds),
			};
		}
	}

	DateTime DateTime::Now() noexcept
	{
		SYSTEMTIME time{};
		::GetLocalTime(&time);
		return FromSystemTime(time);
	}

	DateTime DateTime::UtcNow() noexcept
	{
		SYSTEMTIME time{};
		::GetSystemTime(&time);
		return FromSystemTime(time);
	}
}
