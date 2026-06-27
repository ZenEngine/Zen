#pragma once
#include <ZnCore/CoreTypes.h>
#include <arm_neon.h>
#include <bit>

namespace zen::Simd
{
	using Simd4f = float32x4_t;

	ZEN_FORCEINLINE Simd4f SetZero()
	{
		return vdupq_n_f32(0.0f);
	}

	ZEN_FORCEINLINE Simd4f Set1(float value)
	{
		return vdupq_n_f32(value);
	}

	ZEN_FORCEINLINE Simd4f Set(float x, float y, float z, float w)
	{
		struct alignas(alignof(float32x4_t)) TempFloat4
		{
			float elements[4];
		} temp;
		static_assert(sizeof(TempFloat4) == sizeof(float32x4_t), "Size mismatch!");

		temp.elements[0] = x;
		temp.elements[1] = y;
		temp.elements[2] = z;
		temp.elements[3] = w;
		
		return std::bit_cast<float32x4_t>(temp);
	}

	ZEN_FORCEINLINE Simd4f Add(Simd4f v1, Simd4f v2)
	{
		return vaddq_f32(v1, v2);
	}

	ZEN_FORCEINLINE Simd4f Sub(Simd4f v1, Simd4f v2)
	{
		return vsubq_f32(v1, v2);
	}

	ZEN_FORCEINLINE Simd4f Mul(Simd4f v1, Simd4f v2)
	{
		return vmulq_f32(v1, v2);
	}

	ZEN_FORCEINLINE Simd4f Mul(Simd4f v1, float scale)
	{
		return vmulq_n_f32(v1, scale);
	}

	ZEN_FORCEINLINE Simd4f SplatX(Simd4f v)
	{
#if defined(__aarch64__) || defined(_M_ARM64)
		return vdupq_laneq_f32(v, 0);
#else
		return vdupq_n_f32(vgetq_lane_f32(v, 0));
#endif
	}

	ZEN_FORCEINLINE Simd4f SplatY(Simd4f v)
	{
#if defined(__aarch64__) || defined(_M_ARM64)
		return vdupq_laneq_f32(v, 1);
#else
		return vdupq_n_f32(vgetq_lane_f32(v, 1));
#endif
	}

	ZEN_FORCEINLINE Simd4f SplatZ(Simd4f v)
	{
#if defined(__aarch64__) || defined(_M_ARM64)
		return vdupq_laneq_f32(v, 2);
#else
		return vdupq_n_f32(vgetq_lane_f32(v, 2));
#endif
	}

	ZEN_FORCEINLINE Simd4f SplatW(Simd4f v)
	{
#if defined(__aarch64__) || defined(_M_ARM64)
		return vdupq_laneq_f32(v, 3);
#else
		return vdupq_n_f32(vgetq_lane_f32(v, 3));
#endif
	}

	ZEN_FORCEINLINE Simd4f Div(Simd4f v1, Simd4f v2)
	{
		return vdivq_f32(v1, v2);
	}

	ZEN_FORCEINLINE Simd4f Div(Simd4f v1, float scale)
	{
		return vdivq_f32(v1, vdupq_n_f32(scale));
	}

	ZEN_FORCEINLINE Simd4f CompareEq(Simd4f v1, Simd4f v2)
	{
		return vceqq_f32(v1, v2);
	}

	ZEN_FORCEINLINE Simd4f CompareNeq(Simd4f v1, Simd4f v2)
	{
		return static_cast<Simd4f>(vmvnq_u32(vceqq_f32(v1, v2)));
	}

	ZEN_FORCEINLINE uint32_t Bitmask(Simd4f v)
	{
		static const uint32_t mask_array[4] = { 1, 2, 4, 8 };
		uint32x4_t mma = vandq_u32(vreinterpretq_u32_f32(v), vld1q_u32(mask_array));
		uint32x4_t mmb = vextq_u32(mma, mma, 2);
		uint32x4_t mmc = vorrq_u32(mma, mmb);
		uint32x4_t mmd = vextq_u32(mmc, mmc, 3);
		uint32x4_t mme = vorrq_u32(mmc, mmd);
		return vgetq_lane_u32(mme, 0);
	}

	ZEN_FORCEINLINE float GetX(Simd4f v)
	{
		return vgetq_lane_f32(v, 0);
	}

	ZEN_FORCEINLINE float GetY(Simd4f v)
	{
		return vgetq_lane_f32(v, 1);
	}

	ZEN_FORCEINLINE float GetZ(Simd4f v)
	{
		return vgetq_lane_f32(v, 2);
	}

	ZEN_FORCEINLINE float GetW(Simd4f v)
	{
		return vgetq_lane_f32(v, 3);
	}
}
