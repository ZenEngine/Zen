#pragma once
#include <ZnCore/Hal/Platform.h>
#include <cmath>
#include <numbers>
#include <bit>
#include <type_traits>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

namespace zen
{
	namespace Math
	{
		inline constexpr float KindaSmallNumber{ 1e-4f };
		/** IsNormalized の既定許容(長さ² の 1 からのずれ)。glam の is_normalized と同じ 2e-4。 */
		inline constexpr float NormalizedTolerance{ 2e-4f };
		inline constexpr float Pi{ std::numbers::pi_v<float> };
		inline constexpr float HalfPi{ Pi * 0.5f };
		inline constexpr float TwoPi{ Pi * 2.0f };
		inline constexpr float InvPi{ 1.0f / Pi };

		struct SinCosResult final
		{
			SinCosResult(float inSin, float inCos)
				: sin{ inSin }
				, cos{ inCos }
			{
			}

			float sin;
			float cos;
		};

		[[nodiscard]] ZEN_FORCEINLINE float Abs(float x) noexcept { return std::abs(x); }

		/** [low, high] へ収める(low > high の場合の動作は未定義。NaN は NaN のまま)。 */
		template <typename T>
		[[nodiscard]] ZEN_FORCEINLINE constexpr T Clamp(const T value, const T low, const T high) noexcept
		{
			return value < low ? low : (value > high ? high : value);
		}
		/** [0, 1] へ収める。 */
		[[nodiscard]] ZEN_FORCEINLINE constexpr float Saturate(const float value) noexcept { return Clamp(value, 0.0f, 1.0f); }
		/** a + (b - a)·t(t は範囲外も可 = 外挿。t=0 で a に厳密一致)。 */
		[[nodiscard]] ZEN_FORCEINLINE constexpr float Lerp(const float a, const float b, const float t) noexcept { return a + (b - a) * t; }

		[[nodiscard]] ZEN_FORCEINLINE float Sin(float x) { return std::sin(x); }
		[[nodiscard]] ZEN_FORCEINLINE float Cos(float x) { return std::cos(x); }
		[[nodiscard]] ZEN_FORCEINLINE float Tan(float x) { return std::tan(x); }

		[[nodiscard]] ZEN_FORCEINLINE float Asin(float x) { return std::asin(x); }
		[[nodiscard]] ZEN_FORCEINLINE float Acos(float x) { return std::acos(x); }

		[[nodiscard]] ZEN_FORCEINLINE float Sinh(float x) { return std::sinh(x); }
		[[nodiscard]] ZEN_FORCEINLINE float Cosh(float x) { return std::cosh(x); }
		[[nodiscard]] ZEN_FORCEINLINE float Tanh(float x) { return std::tanh(x); }

		[[nodiscard]] ZEN_FORCEINLINE float Atan2(float y, float x) { return std::atan2(y, x); }

		[[nodiscard]] ZEN_FORCEINLINE SinCosResult SinCos(float angle)
		{
			return { Sin(angle), Cos(angle) };
		}


		[[nodiscard]] ZEN_FORCEINLINE float Exp(float x) noexcept { return std::exp(x); }
		[[nodiscard]] ZEN_FORCEINLINE float Log(float x) noexcept { return std::log(x); }
		[[nodiscard]] ZEN_FORCEINLINE float Log2(float x) noexcept { return std::log2(x); }
		[[nodiscard]] ZEN_FORCEINLINE float Log10(float x) noexcept { return std::log10(x); }

		[[nodiscard]] ZEN_FORCEINLINE float Fabs(float x) noexcept { return std::fabs(x); }
		[[nodiscard]] ZEN_FORCEINLINE float Sqrt(float x) { return std::sqrt(x); }
		[[nodiscard]] ZEN_FORCEINLINE float Pow(float x, float y) { return std::pow(x, y); }
		[[nodiscard]] ZEN_FORCEINLINE float Ceil(float x) { return std::ceil(x); }
		[[nodiscard]] ZEN_FORCEINLINE float Round(float x) { return std::round(x); }
		[[nodiscard]] ZEN_FORCEINLINE float Floor(float x) noexcept { return std::floor(x); }

		[[nodiscard]] ZEN_FORCEINLINE float Sign(float x) noexcept { return static_cast<float>((0.0f < x) - (x < 0.0f)); }

		[[nodiscard]] ZEN_FORCEINLINE constexpr float RadiansToDegrees(float radians) noexcept
		{
			return radians * (180.f / Pi);
		}

		[[nodiscard]] ZEN_FORCEINLINE constexpr float DegreesToRadians(float degrees) noexcept
		{
			return degrees * (Pi / 180.f);
		}

		[[nodiscard]] ZEN_FORCEINLINE bool IsNearlyZero(float x, float absoluteTolerance = KindaSmallNumber) { return Math::Abs(x) <= absoluteTolerance; }

		[[nodiscard]] ZEN_FORCEINLINE constexpr bool IsPowerOfTwo(size_t value) noexcept
		{
			return value != 0 && (value & (value - 1)) == 0;
		}

		/** valueをalignment(2の冪)の倍数へ切り上げる。alignmentは推論に絡めないのでuintptr_t×size_t等の混在呼び出しも通る。 */
		template<typename T>
		[[nodiscard]] ZEN_FORCEINLINE constexpr T AlignUp(T value, std::type_identity_t<T> alignment) noexcept
		{
			return (value + (alignment - 1)) & ~(alignment - 1);
		}

		template<std::size_t Alignment, typename T>
		[[nodiscard]] ZEN_FORCEINLINE constexpr T AlignUp(T value) noexcept
		{
			static_assert(Alignment != 0);
			static_assert((Alignment & (Alignment - 1)) == 0, "Alignment must be power of two.");
			static_assert(std::is_integral_v<T>, "AlignUp requires an integral type.");

			using U = std::make_unsigned_t<T>;
			const U v = static_cast<U>(value);
			const U a = static_cast<U>(Alignment);
			return static_cast<T>((v + (a - 1)) & ~(a - 1));
		}

		[[nodiscard]] ZEN_FORCEINLINE uint32_t FloorLog2(uint32_t x)
		{
#if defined(ZEN_COMPILER_MSVC)
			unsigned long index;
			return ::_BitScanReverse(&index, x) ? index : 0;
			
#elif defined(ZEN_COMPILER_GCC) || defined(ZEN_COMPILER_CLANG)

			return 31 - __builtin_clz(x | 1);
#endif
		}
	}
}