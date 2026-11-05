#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

/**
* 出力のディザの式の CPU 実装(シェーダ ZnShaders/PostProcess/OutputDither.slang と同じ式。テストの基準とパス定数の充填に使う)。
* 設計: Docs/Design/HdrOutput.md §12。
*
* 符号化後の空間(sRGB)で ±1 段の三角分布(TPDF)を足してから、描く先の UNORM(8 bit / 10 bit)へ丸めさせる。
* 模様は 64×64 のブルーノイズ(BlueNoise64.inl)。模様のずらしはフレーム番号だけから決める(同じフレームは同じ画)。
*/
namespace zen::outputdither
{
	/** ブルーノイズの表の辺(画素)。 */
	inline constexpr uint32_t kNoiseSize{ 64 };

	/** ブルーノイズの値(0..255)→ (0, 1) の一様分布。 */
	[[nodiscard]] constexpr float NoiseToUniform(const uint8_t value) noexcept
	{
		return (static_cast<float>(value) + 0.5f) / 256.0f;
	}

	/** (0, 1) の一様分布 → [-1, 1] の三角分布(逆累積)。 */
	[[nodiscard]] inline float Triangular(const float u) noexcept
	{
		const float t{ u * 2.0f - 1.0f };
		return t < 0.0f ? std::sqrt(t + 1.0f) - 1.0f : 1.0f - std::sqrt(1.0f - t);
	}

	/** 符号化後の値(0..1)へ足すディザ。振れ幅は 0 / 1 から 1 段以内で比例して絞る(端の値は変えない)。levels = 1 段の逆数。 */
	[[nodiscard]] inline float Apply(const float encoded, const float noiseUniform, const float levels) noexcept
	{
		const float c{ std::clamp(encoded, 0.0f, 1.0f) };
		const float amplitude{ std::clamp((std::min)(c, 1.0f - c) * levels, 0.0f, 1.0f) };
		return std::clamp(c + Triangular(noiseUniform) * amplitude / levels, 0.0f, 1.0f);
	}

	/** 模様のずらし(R2 列 = 黄金比の 2 次元版。フレームごとに模様全体が動き、時間方向にも偏らない)。animate = false なら 0。 */
	struct Offset final
	{
		uint32_t x{ 0 };
		uint32_t y{ 0 };
	};
	[[nodiscard]] inline Offset FrameOffset(const uint64_t frameIndex, const bool animate) noexcept
	{
		if (!animate)
		{
			return Offset{};
		}
		// R2 列(M. Roberts 2018, "The Unreasonable Effectiveness of Quasirandom Sequences")の 2 次元の係数。
		constexpr double kA1{ 0.7548776662466927 };
		constexpr double kA2{ 0.5698402909980532 };
		const double f{ static_cast<double>(frameIndex % (uint64_t{ 1 } << 32)) };
		const double x{ 0.5 + f * kA1 };
		const double y{ 0.5 + f * kA2 };
		return Offset{ static_cast<uint32_t>((x - std::floor(x)) * kNoiseSize) & (kNoiseSize - 1),
			static_cast<uint32_t>((y - std::floor(y)) * kNoiseSize) & (kNoiseSize - 1) };
	}
}
