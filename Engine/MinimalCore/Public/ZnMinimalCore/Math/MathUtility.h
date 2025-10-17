#pragma once
#include <ZnMinimalCore/Platform.h>
#include <cmath>
#include <numbers>

namespace zen
{
	namespace Math
	{
		inline constexpr float KindaSmallNumber{ 1e-4f };
		inline constexpr float Pi{ std::numbers::pi_v<float> };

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

		[[nodiscard]] ZEN_FORCEINLINE float Sin(float x) { return std::sinf(x); }
		[[nodiscard]] ZEN_FORCEINLINE float Cos(float x) { return std::cosf(x); }
		[[nodiscard]] ZEN_FORCEINLINE float Tan(float x) { return std::tanf(x); }

		[[nodiscard]] ZEN_FORCEINLINE float Asin(float x) { return std::asinf(x); }
		[[nodiscard]] ZEN_FORCEINLINE float Acos(float x) { return std::acosf(x); }

		[[nodiscard]] ZEN_FORCEINLINE float Sinh(float x) { return std::sinhf(x); }
		[[nodiscard]] ZEN_FORCEINLINE float Cosh(float x) { return std::coshf(x); }
		[[nodiscard]] ZEN_FORCEINLINE float Tanh(float x) { return std::tanhf(x); }

		[[nodiscard]] ZEN_FORCEINLINE float Atan2(float y, float x) { return std::atan2f(y, x); }

		[[nodiscard]] ZEN_FORCEINLINE SinCosResult SinCos(float angle)
		{
			return { Sin(angle), Cos(angle) };
		}


		[[nodiscard]] ZEN_FORCEINLINE float Exp(float x) noexcept { return std::expf(x); }
		[[nodiscard]] ZEN_FORCEINLINE float Log(float x) noexcept { return std::logf(x); }
		[[nodiscard]] ZEN_FORCEINLINE float Log2(float x) noexcept { return std::log2f(x); }
		[[nodiscard]] ZEN_FORCEINLINE float Log10(float x) noexcept { return std::log10f(x); }

		[[nodiscard]] ZEN_FORCEINLINE float Fabs(float x) noexcept { return std::fabs(x); }
		[[nodiscard]] ZEN_FORCEINLINE float Sqrt(float x) { return std::sqrtf(x); }
		[[nodiscard]] ZEN_FORCEINLINE float Pow(float x, float y) { return std::powf(x, y); }
		[[nodiscard]] ZEN_FORCEINLINE float Ceil(float x) { return std::ceilf(x); }
		[[nodiscard]] ZEN_FORCEINLINE float Round(float x) { return std::roundf(x); }
		[[nodiscard]] ZEN_FORCEINLINE float Floor(float x) noexcept { return std::floorf(x); }

		[[nodiscard]] ZEN_FORCEINLINE float Sign(float x) noexcept { return (x > 0.0f) - (x < 0.0f); }

		[[nodiscard]] ZEN_FORCEINLINE constexpr float RadiansToDegrees(float radians) noexcept
		{
			return radians * (180.f / Pi);
		}

		[[nodiscard]] ZEN_FORCEINLINE constexpr float DegreesToRadians(float degrees) noexcept
		{
			return degrees * (Pi / 180.f);
		}

		[[nodiscard]] ZEN_FORCEINLINE bool IsNearlyZero(float x, float absoluteTolerance = KindaSmallNumber) { return Math::Abs(x) <= absoluteTolerance; }
	}
}