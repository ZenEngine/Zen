#pragma once

#include <ZnCore/CoreApi.h>
#include <ZnCore/CoreTypes.h>
#include <ZnCore/Math/MathUtility.h>
#include "SimdVector.h"

namespace zen
{
	struct alignas(ZEN_VECTOR_ALIGNMENT) Vector4f final
	{
	public:
		Vector4f() noexcept = default;
		explicit Vector4f(float value) noexcept;

		Vector4f(float x, float y, float z, float w) noexcept;
		Vector4f(const Vector4f& other) noexcept = default;
		Vector4f& operator=(const Vector4f& other) noexcept = default;
		Vector4f(Vector4f&& other) noexcept = default;
		Vector4f& operator=(Vector4f&& other) noexcept = default;
		~Vector4f() noexcept = default;

		/** SIMD レジスタから直接作る(行列の列など、既に 4 成分が揃っている場合)。 */
		explicit Vector4f(Simd::Simd4f value) noexcept;

		[[nodiscard]] bool operator==(const Vector4f& v) const noexcept;
		[[nodiscard]] bool operator!=(const Vector4f& v) const noexcept;

		[[nodiscard]] Vector4f operator+(const Vector4f& v) const noexcept;
		[[nodiscard]] Vector4f operator-(const Vector4f& v) const noexcept;

		[[nodiscard]] float GetX() const noexcept { return _f32[0]; }
		[[nodiscard]] float GetY() const noexcept { return _f32[1]; }
		[[nodiscard]] float GetZ() const noexcept { return _f32[2]; }
		[[nodiscard]] float GetW() const noexcept { return _f32[3]; }

		/** 連続した 4 float へ書き出す(定数バッファ・平面配列などの受け渡し用)。 */
		void Store(float out[4]) const noexcept
		{
			out[0] = _f32[0];
			out[1] = _f32[1];
			out[2] = _f32[2];
			out[3] = _f32[3];
		}

	private:
		union
		{
			float _f32[4];
			Simd::Simd4f _value;
		};
	};

	ZEN_FORCEINLINE Vector4f::Vector4f(const float value) noexcept
		: _value(Simd::Set1(value))
	{
	}

	ZEN_FORCEINLINE Vector4f::Vector4f(float x, float y, float z, float w) noexcept
		: _value(Simd::Set(x, y, z, w))
	{
	}

	ZEN_FORCEINLINE Vector4f::Vector4f(const Simd::Simd4f value) noexcept
		: _value(value)
	{
	}

	ZEN_FORCEINLINE Vector4f Vector4f::operator+(const Vector4f& v) const noexcept
	{
		return Vector4f{ Simd::Add(_value, v._value) };
	}

	ZEN_FORCEINLINE Vector4f Vector4f::operator-(const Vector4f& v) const noexcept
	{
		return Vector4f{ Simd::Sub(_value, v._value) };
	}

	ZEN_FORCEINLINE bool Vector4f::operator==(const Vector4f& v) const noexcept
	{
		return (Simd::Bitmask(Simd::CompareEq(_value, v._value)) == 0x0f);
	}

	ZEN_FORCEINLINE bool Vector4f::operator!=(const Vector4f& v) const noexcept
	{
		return (Simd::Bitmask(Simd::CompareNeq(_value, v._value)) != 0x00);
	}
}