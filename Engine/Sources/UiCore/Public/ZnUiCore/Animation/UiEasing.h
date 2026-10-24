#pragma once

#include <cstdint>

namespace zen::ui
{
	/** イージング関数(t: 0..1 → 0..1)。カスタムカーブは後続。 */
	enum class UiEasing : uint8_t
	{
		Linear,
		QuadIn,
		QuadOut,
		QuadInOut,
		CubicIn,
		CubicOut,
		CubicInOut,
	};

	[[nodiscard]] constexpr float EvaluateEasing(const UiEasing easing, const float t) noexcept
	{
		const float clamped{ t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t) };
		switch (easing)
		{
		case UiEasing::Linear:
			return clamped;
		case UiEasing::QuadIn:
			return clamped * clamped;
		case UiEasing::QuadOut:
			return 1.0f - (1.0f - clamped) * (1.0f - clamped);
		case UiEasing::QuadInOut:
			return clamped < 0.5f
				? 2.0f * clamped * clamped
				: 1.0f - 2.0f * (1.0f - clamped) * (1.0f - clamped);
		case UiEasing::CubicIn:
			return clamped * clamped * clamped;
		case UiEasing::CubicOut:
		{
			const float inverse{ 1.0f - clamped };
			return 1.0f - inverse * inverse * inverse;
		}
		case UiEasing::CubicInOut:
		{
			if (clamped < 0.5f)
			{
				return 4.0f * clamped * clamped * clamped;
			}
			const float inverse{ 1.0f - clamped };
			return 1.0f - 4.0f * inverse * inverse * inverse;
		}
		}
		return clamped;
	}
}
