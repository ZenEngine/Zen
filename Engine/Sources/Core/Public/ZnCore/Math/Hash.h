#pragma once
#include <ZnCore/CoreTypes.h>
#include <ZnCore/Containers/StringView.h>

/*
* 整数ミキサ / 文字列ハッシュの正典(Docs/Design/Random.md §3-3・§5-2)。
* - Mix64: splitmix64 の finalizer(全単射。状態なしハッシュ・ストリーム派生の種)。
* - Fnv1a64: UTF-8 バイト列の FNV-1a 64bit(C# ZnRandom と同一)。
* 値はシリアライズ・golden に入るので変更しない。
*/
namespace zen::Hash
{
	inline constexpr uint64_t GoldenRatio64{ 0x9E3779B97F4A7C15ull };

	[[nodiscard]] constexpr uint64_t Mix64(uint64_t z) noexcept
	{
		z ^= z >> 30;
		z *= 0xBF58476D1CE4E5B9ull;
		z ^= z >> 27;
		z *= 0x94D049BB133111EBull;
		z ^= z >> 31;
		return z;
	}

	/** seed に v を混ぜる(順序依存・全単射の連鎖)。 */
	[[nodiscard]] constexpr uint64_t Combine64(uint64_t seed, uint64_t v) noexcept
	{
		return Mix64(seed ^ Mix64(v + GoldenRatio64));
	}

	[[nodiscard]] constexpr uint64_t Fnv1a64(const char8_t* data, size_t length) noexcept
	{
		uint64_t hash{ 14695981039346656037ull };
		for (size_t i = 0; i < length; ++i)
		{
			hash ^= static_cast<uint8_t>(data[i]);
			hash *= 1099511628211ull;
		}
		return hash;
	}

	[[nodiscard]] constexpr uint64_t Fnv1a64(const Utf8StringView text) noexcept
	{
		return Fnv1a64(text.GetData(), text.Len());
	}
}
