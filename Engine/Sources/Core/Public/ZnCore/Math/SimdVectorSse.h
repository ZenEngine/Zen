#pragma once
#include <ZnCore/CoreTypes.h>
#include <immintrin.h>

namespace zen::Simd
{
	using Simd4f = __m128;

	ZEN_FORCEINLINE Simd4f SetZero()
	{
		return _mm_setzero_ps();
	}

	ZEN_FORCEINLINE Simd4f Set1(float value)
	{
		return _mm_set1_ps(value);
	}

	ZEN_FORCEINLINE Simd4f Set(float x, float y, float z, float w)
	{
		return _mm_setr_ps(x, y, z, w);
	}

	ZEN_FORCEINLINE Simd4f Add(Simd4f v1, Simd4f v2)
	{
		return _mm_add_ps(v1, v2);
	}

	ZEN_FORCEINLINE Simd4f Sub(Simd4f v1, Simd4f v2)
	{
		return _mm_sub_ps(v1, v2);
	}

	ZEN_FORCEINLINE Simd4f Mul(Simd4f v1, Simd4f v2)
	{
		return _mm_mul_ps(v1, v2);
	}

	ZEN_FORCEINLINE Simd4f Mul(Simd4f v1, float scale)
	{
		return _mm_mul_ps(v1, _mm_set1_ps(scale));
	}

	ZEN_FORCEINLINE Simd4f SplatX(Simd4f v)
	{
		return _mm_shuffle_ps(v, v, _MM_SHUFFLE(0, 0, 0, 0));
	}

	ZEN_FORCEINLINE Simd4f SplatY(Simd4f v)
	{
		return _mm_shuffle_ps(v, v, _MM_SHUFFLE(1, 1, 1, 1));
	}

	ZEN_FORCEINLINE Simd4f SplatZ(Simd4f v)
	{
		return _mm_shuffle_ps(v, v, _MM_SHUFFLE(2, 2, 2, 2));
	}

	ZEN_FORCEINLINE Simd4f SplatW(Simd4f v)
	{
		return _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 3, 3, 3));
	}

	ZEN_FORCEINLINE Simd4f Div(Simd4f v1, Simd4f v2)
	{
		return _mm_div_ps(v1, v2);
	}

	ZEN_FORCEINLINE Simd4f Div(Simd4f v1, float scale)
	{
		return _mm_div_ps(v1, _mm_set1_ps(scale));
	}

	ZEN_FORCEINLINE Simd4f CompareEq(Simd4f v1, Simd4f v2)
	{
		return _mm_cmpeq_ps(v1, v2);
	}

	ZEN_FORCEINLINE Simd4f CompareNeq(Simd4f v1, Simd4f v2)
	{
		return _mm_cmpneq_ps(v1, v2);
	}

	ZEN_FORCEINLINE uint32_t Bitmask(Simd4f v)
	{
		return static_cast<uint32_t>(_mm_movemask_ps(v));
	}

	ZEN_FORCEINLINE float GetX(Simd4f v)
	{
		return _mm_cvtss_f32(v);
	}
	
	ZEN_FORCEINLINE float GetY(Simd4f v)
	{
		return (((float*)&(v))[1]);
	}

	ZEN_FORCEINLINE float GetZ(Simd4f v)
	{
		return (((float*)&(v))[2]);
	}

	ZEN_FORCEINLINE float GetW(Simd4f v)
	{
		return (((float*)&(v))[3]);
	}
}
