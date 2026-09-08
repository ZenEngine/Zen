#pragma once
#include <cstdint>

namespace zen
{
	/** Halton 列(radical inverse)。index は 1 始まり。 */
	[[nodiscard]] constexpr float Halton(uint32_t index, const uint32_t base) noexcept
	{
		float f{ 1.0f };
		float r{ 0.0f };
		while (index > 0)
		{
			f /= static_cast<float>(base);
			r += f * static_cast<float>(index % base);
			index /= base;
		}
		return r;
	}

	/** サブピクセルジッタ(ピクセル単位 [-0.5, 0.5])。Halton(2,3) を phaseCount 位相で回す。 */
	struct TemporalJitterPixels final
	{
		float x{ 0.0f };
		float y{ 0.0f };
	};

	[[nodiscard]] constexpr TemporalJitterPixels HaltonJitterPixels(const uint64_t frameIndex, const uint32_t phaseCount) noexcept
	{
		const uint32_t phases{ phaseCount > 0 ? phaseCount : 1u };
		const uint32_t phase{ static_cast<uint32_t>(frameIndex % phases) + 1 }; // Halton は index 1 始まり
		return TemporalJitterPixels{ Halton(phase, 2) - 0.5f, Halton(phase, 3) - 0.5f };
	}

	/**
	* アップスケール比に応じたジッタ系列長。等倍 8 位相を基準に、出力/内部の面積比を掛ける
	* (内部 1 ピクセルが覆う出力ピクセル群に標本が行き渡るように。上限 128)。
	*/
	[[nodiscard]] constexpr uint32_t TemporalJitterPhaseCount(const float renderScale) noexcept
	{
		const float scale{ renderScale > 0.0f && renderScale <= 1.0f ? renderScale : 1.0f };
		const float phases{ 8.0f / (scale * scale) };
		const uint32_t rounded{ static_cast<uint32_t>(phases + 0.5f) };
		return rounded < 8u ? 8u : (rounded > 128u ? 128u : rounded);
	}
}
