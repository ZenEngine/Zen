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

		[[nodiscard]] bool operator==(const Vector4f& v) const noexcept;
		[[nodiscard]] bool operator!=(const Vector4f& v) const noexcept;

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

	ZEN_FORCEINLINE bool Vector4f::operator==(const Vector4f& v) const noexcept
	{
		return (Simd::Bitmask(Simd::CompareEq(_value, v._value)) == 0x0f);
	}

	ZEN_FORCEINLINE bool Vector4f::operator!=(const Vector4f& v) const noexcept
	{
		return (Simd::Bitmask(Simd::CompareNeq(_value, v._value)) != 0x00);
	}
}