#pragma once
// 焼き込み配置の決定経路で使う固定小数(Q16.16)。Docs/Design/ProceduralLandscape.md §6.2「決定性の境界」:
// 決定経路のモジュールでは float/double を使わない(PlacementCookTests の lint が固定)。
// すべて int32/int64 の演算だけで閉じる = コンパイラ構成・FMA・CPU 世代に依らずバイト一致。
#include <cstdint>

namespace zen
{
	/** Q16.16 固定小数(1.0 = 65536)。範囲 ±32768、分解能 1/65536。 */
	using Fixed = int32_t;

	inline constexpr int32_t kFixedShift{ 16 };
	inline constexpr Fixed kFixedOne{ 1 << kFixedShift };
	inline constexpr Fixed kFixedHalf{ kFixedOne / 2 };
	inline constexpr Fixed kFixedMax{ 0x7FFFFFFF };
	inline constexpr Fixed kFixedMin{ static_cast<Fixed>(0x80000000u) };
	/** π(Q16.16。3.14159265 × 65536 = 205887.4 → 205887)。 */
	inline constexpr Fixed kFixedPi{ 205887 };
	inline constexpr Fixed kFixedTwoPi{ 411775 };
	inline constexpr Fixed kFixedHalfPi{ 102944 };

	[[nodiscard]] constexpr Fixed FixedFromInt(int32_t v) noexcept { return v << kFixedShift; }
	/** 分数から(num/den)。den ≠ 0。 */
	[[nodiscard]] constexpr Fixed FixedFromRatio(int64_t num, int64_t den) noexcept
	{
		return static_cast<Fixed>((num << kFixedShift) / den);
	}
	/** 整数部(床)。 */
	[[nodiscard]] constexpr int32_t FixedFloor(Fixed v) noexcept { return v >> kFixedShift; }
	/** 小数部(0..65535)。 */
	[[nodiscard]] constexpr Fixed FixedFrac(Fixed v) noexcept { return v & (kFixedOne - 1); }
	[[nodiscard]] constexpr int32_t FixedRound(Fixed v) noexcept { return (v + kFixedHalf) >> kFixedShift; }
	[[nodiscard]] constexpr Fixed FixedAbs(Fixed v) noexcept { return v < 0 ? -v : v; }
	[[nodiscard]] constexpr Fixed FixedMin(Fixed a, Fixed b) noexcept { return a < b ? a : b; }
	[[nodiscard]] constexpr Fixed FixedMax(Fixed a, Fixed b) noexcept { return a > b ? a : b; }
	[[nodiscard]] constexpr Fixed FixedClamp(Fixed v, Fixed lo, Fixed hi) noexcept { return v < lo ? lo : (v > hi ? hi : v); }
	[[nodiscard]] constexpr Fixed FixedSaturate(Fixed v) noexcept { return FixedClamp(v, 0, kFixedOne); }

	/** 乗算(int64 中間・算術シフト = 床)。 */
	[[nodiscard]] constexpr Fixed FixedMul(Fixed a, Fixed b) noexcept
	{
		return static_cast<Fixed>((static_cast<int64_t>(a) * static_cast<int64_t>(b)) >> kFixedShift);
	}
	/** 除算(int64 中間・0 方向切り捨て)。b == 0 は飽和。 */
	[[nodiscard]] constexpr Fixed FixedDiv(Fixed a, Fixed b) noexcept
	{
		if (b == 0)
		{
			return a < 0 ? kFixedMin : kFixedMax;
		}
		const int64_t q{ (static_cast<int64_t>(a) << kFixedShift) / static_cast<int64_t>(b) };
		return q > kFixedMax ? kFixedMax : (q < kFixedMin ? kFixedMin : static_cast<Fixed>(q));
	}
	/** a + (b − a) × t。 */
	[[nodiscard]] constexpr Fixed FixedLerp(Fixed a, Fixed b, Fixed t) noexcept
	{
		return a + FixedMul(b - a, t);
	}
	/** 3t² − 2t³(t は 0..1 に飽和)。 */
	[[nodiscard]] constexpr Fixed FixedSmoothstep(Fixed t) noexcept
	{
		const Fixed s{ FixedSaturate(t) };
		const Fixed s2{ FixedMul(s, s) };
		return FixedMul(s2, FixedFromInt(3) - 2 * s);
	}
	/** [lo, hi] を [0,1] へ(hi == lo は段差)。 */
	[[nodiscard]] constexpr Fixed FixedInverseLerp(Fixed v, Fixed lo, Fixed hi) noexcept
	{
		if (hi == lo)
		{
			return v >= hi ? kFixedOne : 0;
		}
		return FixedSaturate(FixedDiv(v - lo, hi - lo));
	}

	/** 整数平方根(床)。 */
	[[nodiscard]] constexpr uint32_t ISqrt64(uint64_t v) noexcept
	{
		uint64_t r{ 0 };
		uint64_t bit{ 1ull << 62 };
		while (bit > v)
		{
			bit >>= 2;
		}
		while (bit != 0)
		{
			if (v >= r + bit)
			{
				v -= r + bit;
				r = (r >> 1) + bit;
			}
			else
			{
				r >>= 1;
			}
			bit >>= 2;
		}
		return static_cast<uint32_t>(r);
	}
	/** √v(v ≥ 0。負は 0)。 */
	[[nodiscard]] constexpr Fixed FixedSqrt(Fixed v) noexcept
	{
		if (v <= 0)
		{
			return 0;
		}
		return static_cast<Fixed>(ISqrt64(static_cast<uint64_t>(v) << kFixedShift));
	}
	/** 2 点間の XZ 距離²(int64 Q32.32。差は ±32768 m 内である前提)。 */
	[[nodiscard]] constexpr int64_t FixedDistSq(Fixed dx, Fixed dz) noexcept
	{
		return static_cast<int64_t>(dx) * dx + static_cast<int64_t>(dz) * dz;
	}
	/** 距離²(Q32.32)と半径(Q16.16)の比較: d² ≤ r²。 */
	[[nodiscard]] constexpr bool FixedWithin(int64_t distSq, Fixed radius) noexcept
	{
		return distSq <= static_cast<int64_t>(radius) * radius;
	}

	/**
	* sin(x)(x = ラジアン Q16.16)。整数多項式近似(誤差 ≈ 1e-4)。
	* 区間 [0, π/2] へ折り畳み、t = x / (π/2) に対し sin ≈ 1.5707288 t − 0.6432292 t³ + 0.0727102 t⁵。
	*/
	[[nodiscard]] constexpr Fixed FixedSin(Fixed x) noexcept
	{
		// [0, 2π) へ
		int64_t a{ static_cast<int64_t>(x) % kFixedTwoPi };
		if (a < 0)
		{
			a += kFixedTwoPi;
		}
		bool negate{ false };
		if (a >= kFixedPi)
		{
			a -= kFixedPi;
			negate = true;
		}
		if (a > kFixedHalfPi)
		{
			a = kFixedPi - a;
		}
		const Fixed t{ FixedDiv(static_cast<Fixed>(a), kFixedHalfPi) };
		const Fixed t2{ FixedMul(t, t) };
		const Fixed t3{ FixedMul(t2, t) };
		const Fixed t5{ FixedMul(t3, t2) };
		constexpr Fixed c1{ 102940 }; // 1.5707288
		constexpr Fixed c3{ 42155 };  // 0.6432292
		constexpr Fixed c5{ 4765 };   // 0.0727102
		Fixed s{ FixedMul(c1, t) - FixedMul(c3, t3) + FixedMul(c5, t5) };
		s = FixedClamp(s, 0, kFixedOne);
		return negate ? -s : s;
	}
	[[nodiscard]] constexpr Fixed FixedCos(Fixed x) noexcept { return FixedSin(x + kFixedHalfPi); }

	/**
	* atan2(y, x)(ラジアン Q16.16、−π..π)。整数有理近似(|err| ≈ 0.005 rad)。
	* r = min/max、atan(r) ≈ r × (π/4 + 0.273 × (1 − r)) を象限で折り返す。
	*/
	[[nodiscard]] constexpr Fixed FixedAtan2(Fixed y, Fixed x) noexcept
	{
		if (x == 0 && y == 0)
		{
			return 0;
		}
		const Fixed ax{ FixedAbs(x) }, ay{ FixedAbs(y) };
		const bool swap{ ay > ax };
		const Fixed r{ swap ? FixedDiv(ax, ay) : FixedDiv(ay, ax) }; // 0..1
		constexpr Fixed kQuarterPi{ 51472 }; // π/4
		constexpr Fixed k273{ 17891 };       // 0.273
		Fixed a{ FixedMul(r, kQuarterPi + FixedMul(k273, kFixedOne - r)) };
		if (swap)
		{
			a = kFixedHalfPi - a;
		}
		if (x < 0)
		{
			a = kFixedPi - a;
		}
		return y < 0 ? -a : a;
	}

	/** 0..1 → u16(丸め = +0.5 切り捨て)。 */
	[[nodiscard]] constexpr uint16_t FixedToU16Norm(Fixed v) noexcept
	{
		const Fixed s{ FixedSaturate(v) };
		return static_cast<uint16_t>((static_cast<int64_t>(s) * 65535 + kFixedHalf) >> kFixedShift);
	}
	[[nodiscard]] constexpr Fixed FixedFromU16Norm(uint16_t v) noexcept
	{
		return static_cast<Fixed>((static_cast<int64_t>(v) << kFixedShift) / 65535);
	}
	[[nodiscard]] constexpr Fixed FixedFromU8Norm(uint8_t v) noexcept
	{
		return static_cast<Fixed>((static_cast<int64_t>(v) << kFixedShift) / 255);
	}

	/**
	* Q16.16 → IEEE half のビット列(整数演算のみ。丸め = 切り捨て(0 方向)= 「丸め方向固定」)。
	* 範囲外は ±65504 に飽和。product の一様スケールに使う。
	*/
	[[nodiscard]] constexpr uint16_t FixedToHalfBits(Fixed v) noexcept
	{
		if (v == 0)
		{
			return 0;
		}
		const uint16_t sign{ static_cast<uint16_t>(v < 0 ? 0x8000u : 0u) };
		uint64_t mag{ static_cast<uint64_t>(v < 0 ? -static_cast<int64_t>(v) : static_cast<int64_t>(v)) }; // Q16.16
		// 最上位ビット位置(Q16.16 で 1.0 = bit 16)
		int32_t msb{ 63 };
		while (msb > 0 && ((mag >> msb) & 1ull) == 0)
		{
			--msb;
		}
		const int32_t exponent{ msb - kFixedShift }; // 2^exponent ≤ |v|
		if (exponent > 15)
		{
			return static_cast<uint16_t>(sign | 0x7BFFu); // 65504
		}
		if (exponent >= -14)
		{
			// 正規化数: 仮数 10 bit = mag の msb 直下 10 bit(切り捨て)
			const uint32_t mant{ static_cast<uint32_t>(msb >= 10 ? (mag >> (msb - 10)) & 0x3FFu : (mag << (10 - msb)) & 0x3FFu) };
			return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exponent + 15) << 10) | mant);
		}
		// 非正規化: 2^-24 単位(Q16.16 の 1 LSB = 2^-16 = 2^8 単位 → 左 8 bit)
		const uint64_t sub{ mag << (24 - kFixedShift) };
		return static_cast<uint16_t>(sign | static_cast<uint32_t>(sub > 0x3FFu ? 0x3FFu : sub));
	}
}
