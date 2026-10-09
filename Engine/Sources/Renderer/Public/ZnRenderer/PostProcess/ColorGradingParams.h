#pragma once
#include <ZnRenderer/PostProcess/PostProcessParamsCommon.h>
#include <ZnCore/Math/Vector4.h>
#include <bit>

namespace zen
{
	/**
	* カラーグレーディング(トーンマップの前・露出の後にシーン参照で掛ける)。順は
	* ホワイトバランス(色温度・ティント)→ ACEScct で Offset(全体)→ Lift(白を固定して黒側)→ Gain(黒を固定して白側)→
	* Gamma(両端を固定して中間)→ コントラスト(ピボット)→ 彩度・色相。
	* 式は ColorGradeMath.h、設計は Docs/Design/ColorGrading.md。既定値では何もしない(パスは計算を飛ばす)。
	*
	* ホイール(lift / gamma / gain / offset)は Vector4f = (r, g, b, master)。チャンネル c の実効値は Lift / Gamma / Offset = c + master、
	* Gain = c × master(Gain だけ掛け算 = 既定 (1, 1, 1, 1))。属性 ColorGradingMode で詳細パネルがカラーホイールを出す。
	*/
	ZNSTRUCT()
	struct ZNRENDERER_API ColorGradingParams final
	{
		ZEN_REFLECT_BODY_VALUE()

		ZNPROPERTY(InlineEditConditionToggle) bool override_temperature : 1 { false };
		ZNPROPERTY(InlineEditConditionToggle) bool override_tint : 1 { false };
		ZNPROPERTY(InlineEditConditionToggle) bool override_lift : 1 { false };
		ZNPROPERTY(InlineEditConditionToggle) bool override_gamma : 1 { false };
		ZNPROPERTY(InlineEditConditionToggle) bool override_gain : 1 { false };
		ZNPROPERTY(InlineEditConditionToggle) bool override_offset : 1 { false };
		ZNPROPERTY(InlineEditConditionToggle) bool override_contrast : 1 { false };
		ZNPROPERTY(InlineEditConditionToggle) bool override_pivot : 1 { false };
		ZNPROPERTY(InlineEditConditionToggle) bool override_saturation : 1 { false };
		ZNPROPERTY(InlineEditConditionToggle) bool override_hue : 1 { false };

		/** 白とみなす光の色温度(K)。6500 = そのまま。低いほど「暖かい光で撮った」とみなして青へ補正する。 */
		ZNPROPERTY(EditCondition = override_temperature) float temperature{ 6500.0f };
		/** 昼光の軌跡に直交する緑〜マゼンタのずれ(-100〜100。正 = マゼンタへ補正)。 */
		ZNPROPERTY(EditCondition = override_tint) float tint{ 0.0f };
		/** 暗部(白を固定して黒側を動かす)。 */
		ZNPROPERTY(EditCondition = override_lift, ColorGradingMode = Lift) Vector4f lift{ 0.0f, 0.0f, 0.0f, 0.0f };
		/** 中間(黒と白を固定して中間を動かす。正で明るく)。 */
		ZNPROPERTY(EditCondition = override_gamma, ColorGradingMode = Gamma) Vector4f gamma{ 0.0f, 0.0f, 0.0f, 0.0f };
		/** 明部(黒を固定して白側を掛け算で動かす)。 */
		ZNPROPERTY(EditCondition = override_gain, ColorGradingMode = Gain) Vector4f gain{ 1.0f, 1.0f, 1.0f, 1.0f };
		/** 全体の平行移動。 */
		ZNPROPERTY(EditCondition = override_offset, ColorGradingMode = Offset) Vector4f offset{ 0.0f, 0.0f, 0.0f, 0.0f };
		/** ピボットを中心にした傾き(1 = そのまま)。 */
		ZNPROPERTY(EditCondition = override_contrast) float contrast{ 1.0f };
		/** コントラストの中心(ACEScct の値。0.4136 = 18% グレー)。 */
		ZNPROPERTY(EditCondition = override_pivot) float pivot{ kDefaultPivot };
		/** 彩度(1 = そのまま / 0 = 白黒)。 */
		ZNPROPERTY(EditCondition = override_saturation) float saturation{ 1.0f };
		/** 色相の回転(度)。 */
		ZNPROPERTY(EditCondition = override_hue) float hue{ 0.0f };

		static constexpr float kDefaultPivot{ 0.4135884f };
		static constexpr float kMinTemperature{ 1500.0f };
		static constexpr float kMaxTemperature{ 15000.0f };

		/** 既定値から変わっていて、パスで計算する意味があるか。 */
		[[nodiscard]] bool IsActive() const noexcept
		{
			const ColorGradingParams defaults{};
			return temperature != defaults.temperature || tint != defaults.tint || lift != defaults.lift || gamma != defaults.gamma
				|| gain != defaults.gain || offset != defaults.offset || contrast != defaults.contrast
				|| saturation != defaults.saturation || hue != defaults.hue;
		}

		[[nodiscard]] static constexpr bool IsFiniteValue(const float value) noexcept
		{
			return (std::bit_cast<uint32_t>(value) & 0x7F800000u) != 0x7F800000u;
		}

		/** 非有限は fallback、有限な範囲外は上下限へ寄せる。 */
		[[nodiscard]] static constexpr float FixValue(const float value, const float fallback, const float low, const float high) noexcept
		{
			if (!IsFiniteValue(value)) { return fallback; }
			return value < low ? low : (value > high ? high : value);
		}

		/** ホイール(r, g, b, master)の範囲と有限値。rgb は [low, high]、master は [masterLow, masterHigh]。 */
		[[nodiscard]] static Vector4f FixWheel(const Vector4f& wheel, const Vector4f& fallback, const float low, const float high,
			const float masterLow, const float masterHigh) noexcept
		{
			return Vector4f{ FixValue(wheel.GetX(), fallback.GetX(), low, high), FixValue(wheel.GetY(), fallback.GetY(), low, high),
				FixValue(wheel.GetZ(), fallback.GetZ(), low, high), FixValue(wheel.GetW(), fallback.GetW(), masterLow, masterHigh) };
		}

		/** 範囲と有限値を保証した値(パスが読む直前に通す)。 */
		[[nodiscard]] ColorGradingParams Sanitized() const noexcept
		{
			const ColorGradingParams d{};
			ColorGradingParams r{ *this };
			r.temperature = FixValue(temperature, d.temperature, kMinTemperature, kMaxTemperature);
			r.tint = FixValue(tint, d.tint, -100.0f, 100.0f);
			r.lift = FixWheel(lift, d.lift, -1.0f, 1.0f, -1.0f, 1.0f);
			r.gamma = FixWheel(gamma, d.gamma, -1.0f, 1.0f, -1.0f, 1.0f);
			r.gain = FixWheel(gain, d.gain, 0.0f, 4.0f, 0.0f, 4.0f);
			r.offset = FixWheel(offset, d.offset, -1.0f, 1.0f, -1.0f, 1.0f);
			r.contrast = FixValue(contrast, d.contrast, 0.0f, 4.0f);
			r.pivot = FixValue(pivot, d.pivot, 0.0f, 1.0f);
			r.saturation = FixValue(saturation, d.saturation, 0.0f, 4.0f);
			r.hue = FixValue(hue, d.hue, -180.0f, 180.0f);
			return r;
		}

		static void BlendOverridden(ColorGradingParams& dst, const ColorGradingParams& src, const float alpha) noexcept
		{
			// 補間の前に両側を範囲内の有限値にする(LocalExposureParams と同じ理由: NaN / 巨大値が上位の層で消えないため)。
			const ColorGradingParams a{ dst.Sanitized() };
			const ColorGradingParams b{ src.Sanitized() };
			const auto wheel = [alpha](const Vector4f& from, const Vector4f& to) noexcept
			{
				return Vector4f{ pp::BlendLinear(from.GetX(), to.GetX(), alpha), pp::BlendLinear(from.GetY(), to.GetY(), alpha),
					pp::BlendLinear(from.GetZ(), to.GetZ(), alpha), pp::BlendLinear(from.GetW(), to.GetW(), alpha) };
			};
			// 色温度は逆数(mired)空間で混ぜる(見た目の変化は色温度の逆数に比例する)。
			if (src.override_temperature) { dst.temperature = pp::BlendReciprocal(a.temperature, b.temperature, alpha); }
			if (src.override_tint) { dst.tint = pp::BlendLinear(a.tint, b.tint, alpha); }
			if (src.override_lift) { dst.lift = wheel(a.lift, b.lift); }
			if (src.override_gamma) { dst.gamma = wheel(a.gamma, b.gamma); }
			if (src.override_gain) { dst.gain = wheel(a.gain, b.gain); }
			if (src.override_offset) { dst.offset = wheel(a.offset, b.offset); }
			if (src.override_contrast) { dst.contrast = pp::BlendLinear(a.contrast, b.contrast, alpha); }
			if (src.override_pivot) { dst.pivot = pp::BlendLinear(a.pivot, b.pivot, alpha); }
			if (src.override_saturation) { dst.saturation = pp::BlendLinear(a.saturation, b.saturation, alpha); }
			if (src.override_hue) { dst.hue = pp::BlendLinear(a.hue, b.hue, alpha); }
		}
	};
}
