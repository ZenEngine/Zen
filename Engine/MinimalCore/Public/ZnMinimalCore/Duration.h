#pragma once
#include <cstdint>
#include <optional>

namespace zen
{
	/**
	* 136年まで表せるDuration
	*/
	struct Duration final
	{
	public:
		constexpr Duration(uint32_t secs, uint32_t nanos)
			: _secs{ secs }
			, _nanos{ nanos }
		{
		}

		uint64_t AsNanoSeconds()
		{
			return static_cast<uint64_t>(_secs) * nanosPerSec + _nanos;
		}

		[[nodiscard]]
		std::optional<Duration> CheckedSub(Duration duration) const
		{
			if (duration._secs > _secs)
			{
				return std::nullopt;
			}
			
			uint32_t newSecs{ _secs - duration._secs };
			uint32_t newNanos{};
			if (_nanos >= duration._nanos)
			{
				newNanos = _nanos - duration._nanos;
			}
			else
			{
				// ナノ秒を引くのに秒を繰り下げる必要がある
				if (newSecs == 0) { return std::nullopt; } // 秒がもうないので減らせない
				newSecs -= 1;
				newNanos = _nanos + nanosPerSec - duration._nanos;
			}

			return Duration{ newSecs, newNanos };
		}

		[[nodiscard]]
		Duration SaturatingSub(Duration duration) const
		{
			return CheckedSub(duration).value_or(Duration{ 0, 0 });
		}

		static Duration FromNanoSeconds(uint64_t nanos)
		{
			constexpr uint32_t NanosPerSec{ 1'000'000'000 };
			const uint32_t subSecNanos{ nanos % NanosPerSec };
			return Duration(nanos / NanosPerSec, subSecNanos);
		}

		static Duration FromSeconds(double secs)
		{
			return Duration(0, 0);
		}

		auto operator<=>(const Duration&) const = default;

	private:
		inline static constexpr uint32_t nanosPerSec{ 1'000'000'000 };

		/// 秒の部分
		uint32_t _secs{};
		/// ナノ秒の部分
		uint32_t _nanos{};
	};
}