#pragma once

// float32 → float16(IEEE 754 half)。cook の HDR 経路(キューブの RGBA16F 化、2D の BC6H 入力)で共有する。
// ここが唯一の実装 — 変換規則を各所で書き直さない。
#include <cstdint>
#include <cstring>

namespace zen
{
	/** float32 → float16(round-to-nearest-even。非正規化数 / inf / NaN 対応)。 */
	[[nodiscard]] inline uint16_t FloatToHalf(const float value) noexcept
	{
		uint32_t bits{ 0 };
		std::memcpy(&bits, &value, sizeof(bits));
		const uint32_t sign{ (bits >> 16) & 0x8000u };
		const int32_t exponent{ static_cast<int32_t>((bits >> 23) & 0xFFu) - 127 + 15 };
		uint32_t mantissa{ bits & 0x7FFFFFu };

		if (exponent >= 31)
		{
			// オーバーフロー/inf/NaN。NaN はペイロード 1bit を残す。
			const bool isNan{ ((bits & 0x7F800000u) == 0x7F800000u) && mantissa != 0 };
			return static_cast<uint16_t>(sign | 0x7C00u | (isNan ? 0x200u : 0u));
		}
		if (exponent <= 0)
		{
			if (exponent < -10)
			{
				return static_cast<uint16_t>(sign); // ±0 へフラッシュ
			}
			// 非正規化: 隠れ 1 を戻してから右シフト(丸め付き)。
			mantissa |= 0x800000u;
			const uint32_t shift{ static_cast<uint32_t>(14 - exponent) };
			const uint32_t rounded{ (mantissa + (1u << (shift - 1)) - 1u
				+ ((mantissa >> shift) & 1u)) >> shift };
			return static_cast<uint16_t>(sign | rounded);
		}
		// 正規化数: 仮数 23→10bit(round-to-nearest-even)。
		const uint32_t roundBit{ 0x1000u };
		mantissa += roundBit - 1u + ((mantissa >> 13) & 1u);
		if (mantissa & 0x800000u)
		{
			mantissa = 0;
			if (exponent + 1 >= 31)
			{
				return static_cast<uint16_t>(sign | 0x7C00u); // 丸めで inf へ
			}
			return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exponent + 1) << 10));
		}
		return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exponent) << 10) | (mantissa >> 13));
	}

	/** float16 → float32(逆変換。read-back / テスト用)。 */
	[[nodiscard]] inline float HalfToFloat(const uint16_t half) noexcept
	{
		const uint32_t sign{ static_cast<uint32_t>(half & 0x8000u) << 16 };
		const uint32_t exponent{ static_cast<uint32_t>(half >> 10) & 0x1Fu };
		const uint32_t mantissa{ static_cast<uint32_t>(half) & 0x3FFu };
		uint32_t bits{ 0 };
		if (exponent == 0)
		{
			if (mantissa != 0)
			{
				// 非正規化 half → 正規化 float。先頭ビットまで左シフトして指数を詰め直す。
				uint32_t m{ mantissa };
				int32_t e{ -1 };
				do
				{
					m <<= 1;
					++e;
				} while ((m & 0x400u) == 0);
				bits = sign | (static_cast<uint32_t>(127 - 15 - e) << 23) | ((m & 0x3FFu) << 13);
			}
			else
			{
				bits = sign; // ±0
			}
		}
		else if (exponent == 31)
		{
			bits = sign | 0x7F800000u | (mantissa << 13); // inf / NaN
		}
		else
		{
			bits = sign | ((exponent + 127u - 15u) << 23) | (mantissa << 13);
		}
		float value{ 0.0f };
		std::memcpy(&value, &bits, sizeof(value));
		return value;
	}
}
