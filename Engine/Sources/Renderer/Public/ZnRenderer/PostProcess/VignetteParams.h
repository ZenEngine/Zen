#pragma once
#include <ZnRenderer/PostProcess/PostProcessParamsCommon.h>
#include <bit>

namespace zen
{
	/**
	* ビネット(画面の周辺を暗くする。トーンマップの前にリニアで掛ける = レンズの周辺減光と同じ)。
	* 係数 = 1 − intensity × smoothstep(size, size + feather, d)。d = 画面中心からの距離(短い辺の半分 = 1。roundness で縦横比を補正)。
	* 設計は Docs/Design/ColorGrading.md。既定は intensity 0(= 何もしない)。
	*/
	ZNSTRUCT()
	struct ZNRENDERER_API VignetteParams final
	{
		ZEN_REFLECT_BODY_VALUE()

		ZNPROPERTY(InlineEditConditionToggle) bool override_intensity : 1 { false };
		ZNPROPERTY(InlineEditConditionToggle) bool override_size : 1 { false };
		ZNPROPERTY(InlineEditConditionToggle) bool override_feather : 1 { false };
		ZNPROPERTY(InlineEditConditionToggle) bool override_roundness : 1 { false };

		/** 暗くする強さ(0 = 無効 / 1 = 外側は黒)。 */
		ZNPROPERTY(EditCondition = override_intensity) float intensity{ 0.0f };
		/** 暗くなり始める距離(0 = 中心から / 1 = 短い辺の端)。 */
		ZNPROPERTY(EditCondition = override_size) float size{ 0.5f };
		/** 暗くなりきるまでの幅。 */
		ZNPROPERTY(EditCondition = override_feather) float feather{ 0.5f };
		/** 形(1 = 真円 / 0 = 画面の縦横比に沿う楕円)。 */
		ZNPROPERTY(EditCondition = override_roundness) float roundness{ 1.0f };

		[[nodiscard]] constexpr bool IsActive() const noexcept { return intensity > 0.0f; }

		[[nodiscard]] static constexpr float FixValue(const float value, const float fallback, const float low, const float high) noexcept
		{
			if ((std::bit_cast<uint32_t>(value) & 0x7F800000u) == 0x7F800000u) { return fallback; }
			return value < low ? low : (value > high ? high : value);
		}

		[[nodiscard]] constexpr VignetteParams Sanitized() const noexcept
		{
			const VignetteParams d{};
			VignetteParams r{ *this };
			r.intensity = FixValue(intensity, d.intensity, 0.0f, 1.0f);
			r.size = FixValue(size, d.size, 0.0f, 2.0f);
			r.feather = FixValue(feather, d.feather, 0.001f, 2.0f);
			r.roundness = FixValue(roundness, d.roundness, 0.0f, 1.0f);
			return r;
		}

		static constexpr void BlendOverridden(VignetteParams& dst, const VignetteParams& src, const float alpha) noexcept
		{
			const VignetteParams a{ dst.Sanitized() };
			const VignetteParams b{ src.Sanitized() };
			if (src.override_intensity) { dst.intensity = pp::BlendLinear(a.intensity, b.intensity, alpha); }
			if (src.override_size) { dst.size = pp::BlendLinear(a.size, b.size, alpha); }
			if (src.override_feather) { dst.feather = pp::BlendLinear(a.feather, b.feather, alpha); }
			if (src.override_roundness) { dst.roundness = pp::BlendLinear(a.roundness, b.roundness, alpha); }
		}
	};
}
