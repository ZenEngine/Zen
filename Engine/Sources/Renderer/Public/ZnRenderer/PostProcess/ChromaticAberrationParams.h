#pragma once
#include <ZnRenderer/PostProcess/PostProcessParamsCommon.h>
#include <bit>

namespace zen
{
	/**
	* 色収差(画面の周辺で R を外へ・B を内へずらして読む。G はそのまま)。トーンマップのパスがシーンを読むときに掛ける。
	* ずれ = intensity × 画面の幅 × smoothstep(startOffset, 1, r)(r = 中心 0・隅 1)。設計は Docs/Design/ColorGrading.md。
	* 既定は intensity 0(= 何もしない。読みも従来の 1:1)。
	*/
	ZNSTRUCT()
	struct ZNRENDERER_API ChromaticAberrationParams final
	{
		ZEN_REFLECT_BODY_VALUE()

		ZNPROPERTY(InlineEditConditionToggle) bool override_intensity : 1 { false };
		ZNPROPERTY(InlineEditConditionToggle) bool override_startOffset : 1 { false };

		/** 画面の隅でのずれ(画面の幅に対する割合。0〜0.05)。 */
		ZNPROPERTY(EditCondition = override_intensity) float intensity{ 0.0f };
		/** 効き始める半径(0 = 中心から / 1 = 隅だけ)。 */
		ZNPROPERTY(EditCondition = override_startOffset) float startOffset{ 0.0f };

		static constexpr float kMaxIntensity{ 0.05f };

		[[nodiscard]] constexpr bool IsActive() const noexcept { return intensity > 0.0f; }

		[[nodiscard]] static constexpr float FixValue(const float value, const float fallback, const float low, const float high) noexcept
		{
			if ((std::bit_cast<uint32_t>(value) & 0x7F800000u) == 0x7F800000u) { return fallback; }
			return value < low ? low : (value > high ? high : value);
		}

		[[nodiscard]] constexpr ChromaticAberrationParams Sanitized() const noexcept
		{
			const ChromaticAberrationParams d{};
			ChromaticAberrationParams r{ *this };
			r.intensity = FixValue(intensity, d.intensity, 0.0f, kMaxIntensity);
			r.startOffset = FixValue(startOffset, d.startOffset, 0.0f, 0.999f);
			return r;
		}

		static constexpr void BlendOverridden(ChromaticAberrationParams& dst, const ChromaticAberrationParams& src, const float alpha) noexcept
		{
			const ChromaticAberrationParams a{ dst.Sanitized() };
			const ChromaticAberrationParams b{ src.Sanitized() };
			if (src.override_intensity) { dst.intensity = pp::BlendLinear(a.intensity, b.intensity, alpha); }
			if (src.override_startOffset) { dst.startOffset = pp::BlendLinear(a.startOffset, b.startOffset, alpha); }
		}
	};
}
