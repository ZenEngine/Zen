#include <ZnTextureCook/EquirectToCube.h>

#include <ZnCore/Math/MathUtility.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <vector>

namespace zen
{
	namespace
	{
		// float32 → float16(IEEE 754 half。round-to-nearest-even。非正規/inf/NaN 対応)。
		[[nodiscard]] uint16_t FloatToHalf(const float value)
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

		// D3D キューブ面 index(+X,-X,+Y,-Y,+Z,-Z)+面内 uv[0,1] → 方向(SkyLightCapture.slang の
		// CubeDirection と同一写像。ここが真実の複製なので変更時は両方を揃えること)。
		void CubeDirection(const uint32_t face, const float u, const float v, float outDir[3])
		{
			const float sx{ u * 2.0f - 1.0f };
			const float sy{ v * 2.0f - 1.0f };
			float x, y, z;
			switch (face)
			{
			case 0:  x = 1.0f;  y = -sy;   z = -sx;   break; // +X
			case 1:  x = -1.0f; y = -sy;   z = sx;    break; // -X
			case 2:  x = sx;    y = 1.0f;  z = sy;    break; // +Y
			case 3:  x = sx;    y = -1.0f; z = -sy;   break; // -Y
			case 4:  x = sx;    y = -sy;   z = 1.0f;  break; // +Z
			default: x = -sx;   y = -sy;   z = -1.0f; break; // -Z
			}
			const float invLen{ 1.0f / std::sqrt(x * x + y * y + z * z) };
			outDir[0] = x * invLen;
			outDir[1] = y * invLen;
			outDir[2] = z * invLen;
		}

		// equirect のバイリニアサンプル(U wrap / V クランプ)。dir は正規化済み。
		void SampleEquirect(const float* rgba, const uint32_t width, const uint32_t height,
			const float dir[3], float outColor[4])
		{
			// 方向 → equirect UV(SkyLightCapture.slang の DirectionToEquirectUv と同一)。
			const float u{ std::atan2(dir[2], dir[0]) * (0.5f / Math::Pi) + 0.5f };
			const float v{ std::acos(std::clamp(dir[1], -1.0f, 1.0f)) / Math::Pi };

			const float fx{ u * static_cast<float>(width) - 0.5f };
			const float fy{ v * static_cast<float>(height) - 0.5f };
			const int32_t x0{ static_cast<int32_t>(std::floor(fx)) };
			const int32_t y0{ static_cast<int32_t>(std::floor(fy)) };
			const float tx{ fx - static_cast<float>(x0) };
			const float ty{ fy - static_cast<float>(y0) };

			const auto wrapX = [width](int32_t x) -> uint32_t
			{
				const int32_t w{ static_cast<int32_t>(width) };
				return static_cast<uint32_t>(((x % w) + w) % w);
			};
			const auto clampY = [height](int32_t y) -> uint32_t
			{
				return static_cast<uint32_t>(std::clamp(y, 0, static_cast<int32_t>(height) - 1));
			};

			const uint32_t x[2]{ wrapX(x0), wrapX(x0 + 1) };
			const uint32_t y[2]{ clampY(y0), clampY(y0 + 1) };
			const float weight[4]{ (1.0f - tx) * (1.0f - ty), tx * (1.0f - ty), (1.0f - tx) * ty, tx * ty };
			const float* p[4]{
				rgba + (static_cast<size_t>(y[0]) * width + x[0]) * 4u,
				rgba + (static_cast<size_t>(y[0]) * width + x[1]) * 4u,
				rgba + (static_cast<size_t>(y[1]) * width + x[0]) * 4u,
				rgba + (static_cast<size_t>(y[1]) * width + x[1]) * 4u };
			for (int c{ 0 }; c < 4; ++c)
			{
				outColor[c] = p[0][c] * weight[0] + p[1][c] * weight[1] + p[2][c] * weight[2] + p[3][c] * weight[3];
			}
		}

		[[nodiscard]] uint32_t FloorPow2(const uint32_t value)
		{
			uint32_t result{ 1 };
			while ((result << 1) <= value)
			{
				result <<= 1;
			}
			return result;
		}
	}

	bool BuildCubeFromEquirectRgba32f(
		const float* rgba, const uint32_t width, const uint32_t height,
		uint32_t faceSize, const bool generateMips, CubeBuildResult& out)
	{
		if (rgba == nullptr || width == 0 || height == 0)
		{
			return false;
		}
		if (faceSize == 0)
		{
			faceSize = std::clamp(FloorPow2(height / 2u), 16u, 2048u); // 自動: 高さ/2 の 2 の冪
		}
		if ((faceSize & (faceSize - 1u)) != 0u)
		{
			return false; // mip チェーンの単純化のため 2 の冪のみ
		}

		uint32_t mipCount{ 1 };
		if (generateMips)
		{
			for (uint32_t size{ faceSize }; size > 1u; size >>= 1u)
			{
				++mipCount;
			}
		}

		// face-major(face 外側 × mip 内側)= D3D12 サブリソース順。総バイト数を先に確定。
		size_t bytesPerFace{ 0 };
		for (uint32_t mip{ 0 }; mip < mipCount; ++mip)
		{
			const uint32_t mipSize{ faceSize >> mip };
			bytesPerFace += static_cast<size_t>(mipSize) * mipSize * 4u * sizeof(uint16_t);
		}
		out.faceSize = faceSize;
		out.mipCount = mipCount;
		out.pixels.resize(bytesPerFace * 6u);

		// mip0 の float 作業バッファ(面ごと)→ 逐次 2x2 ボックスで縮小しつつ half へ変換。
		std::vector<float> mipPixels(static_cast<size_t>(faceSize) * faceSize * 4u);
		std::vector<float> nextPixels(static_cast<size_t>(faceSize / 2u) * (faceSize / 2u) * 4u);

		for (uint32_t face{ 0 }; face < 6u; ++face)
		{
			// ---- mip0: equirect → 面(バイリニア)。 ----
			for (uint32_t y{ 0 }; y < faceSize; ++y)
			{
				for (uint32_t x{ 0 }; x < faceSize; ++x)
				{
					const float u{ (static_cast<float>(x) + 0.5f) / static_cast<float>(faceSize) };
					const float v{ (static_cast<float>(y) + 0.5f) / static_cast<float>(faceSize) };
					float dir[3];
					CubeDirection(face, u, v, dir);
					SampleEquirect(rgba, width, height, dir, &mipPixels[(static_cast<size_t>(y) * faceSize + x) * 4u]);
				}
			}

			// ---- 各 mip: half へ書き出し → 2x2 ボックスで次の mip を作る。 ----
			std::byte* dst{ out.pixels.data() + static_cast<size_t>(face) * bytesPerFace };
			uint32_t mipSize{ faceSize };
			const float* src{ mipPixels.data() };
			for (uint32_t mip{ 0 }; mip < mipCount; ++mip)
			{
				uint16_t* half{ reinterpret_cast<uint16_t*>(dst) };
				const size_t texelCount{ static_cast<size_t>(mipSize) * mipSize };
				for (size_t i{ 0 }; i < texelCount * 4u; ++i)
				{
					half[i] = FloatToHalf(src[i]);
				}
				dst += texelCount * 4u * sizeof(uint16_t);

				if (mip + 1u < mipCount)
				{
					const uint32_t nextSize{ mipSize >> 1u };
					float* next{ (src == mipPixels.data()) ? nextPixels.data() : mipPixels.data() };
					for (uint32_t y{ 0 }; y < nextSize; ++y)
					{
						for (uint32_t x{ 0 }; x < nextSize; ++x)
						{
							float* d{ next + (static_cast<size_t>(y) * nextSize + x) * 4u };
							for (int c{ 0 }; c < 4; ++c)
							{
								const float a{ src[((static_cast<size_t>(y) * 2u) * mipSize + x * 2u) * 4u + c] };
								const float b{ src[((static_cast<size_t>(y) * 2u) * mipSize + x * 2u + 1u) * 4u + c] };
								const float e{ src[((static_cast<size_t>(y) * 2u + 1u) * mipSize + x * 2u) * 4u + c] };
								const float f{ src[((static_cast<size_t>(y) * 2u + 1u) * mipSize + x * 2u + 1u) * 4u + c] };
								d[c] = (a + b + e + f) * 0.25f;
							}
						}
					}
					src = next;
					mipSize = nextSize;
				}
			}
		}
		return true;
	}
}
