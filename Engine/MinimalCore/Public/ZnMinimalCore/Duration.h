#pragma once
#include <cstdint>

namespace zen
{
	struct Duration final
	{
	public:

		static Duration FromNanoseconds(uint64_t nanos)
		{
			constexpr uint32_t NanosPerSec{ 1'000'000'000 };
			const uint32_t subSecNanos{ nanos % NanosPerSec };
			return Duration(nanos / NanosPerSec, subSecNanos);
		}

	private:
		Duration(uint64_t secs, uint32_t nanos)
			: _secs{ secs }
			, _nanos{ nanos }
		{

		}
		/// 秒の部分
		uint64_t _secs{};
		/// ナノ秒の部分
		uint32_t _nanos{};
	};
}