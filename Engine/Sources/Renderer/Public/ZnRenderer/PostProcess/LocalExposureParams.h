#pragma once
#include <ZnRenderer/PostProcess/PostProcessParamsCommon.h>
#include <bit>

namespace zen
{
	/**
	* ローカル露出(全体露出とトーンマップの間に掛ける、画素ごとの無次元の EV 補正)。
	* 全体露出が「中間」とみなす輝度(ピボット)から離れた低周波の明暗だけを圧縮し、細部のコントラストは保つ。
	* 式は LocalExposureMath.h、設計は Docs/Design/LocalExposureImplementationPlan.md。
	* 形式は PostProcessParamsCommon.h を参照。既定は strength 0(= パスを積まない。既存の見た目を変えない)。
	*/
	ZNSTRUCT()
	struct ZNRENDERER_API LocalExposureParams final
	{
		ZEN_REFLECT_BODY_VALUE()

		ZNPROPERTY(InlineEditConditionToggle) bool override_strength : 1 { false };
		ZNPROPERTY(InlineEditConditionToggle) bool override_shadowContrast : 1 { false };
		ZNPROPERTY(InlineEditConditionToggle) bool override_highlightContrast : 1 { false };
		ZNPROPERTY(InlineEditConditionToggle) bool override_maxBrightenEV : 1 { false };
		ZNPROPERTY(InlineEditConditionToggle) bool override_maxDarkenEV : 1 { false };
		ZNPROPERTY(InlineEditConditionToggle) bool override_softMix : 1 { false };

		/** 補正の強さ(0 = 無効 / 1 = 式どおり)。 */
		ZNPROPERTY(EditCondition = override_strength) float strength{ 0.0f };
		/** ピボットより暗い側の base の傾き(1 = そのまま / 0 = ピボットまで持ち上げる)。 */
		ZNPROPERTY(EditCondition = override_shadowContrast) float shadowContrast{ 0.5f };
		/** ピボットより明るい側の base の傾き(1 = そのまま / 0 = ピボットまで抑える)。 */
		ZNPROPERTY(EditCondition = override_highlightContrast) float highlightContrast{ 0.5f };
		/** 明るくする補正の上限(EV)。 */
		ZNPROPERTY(EditCondition = override_maxBrightenEV) float maxBrightenEV{ 2.0f };
		/** 暗くする補正の上限(EV)。 */
		ZNPROPERTY(EditCondition = override_maxDarkenEV) float maxDarkenEV{ 2.0f };
		/** base の混合(0 = 輪郭を保つ base / 1 = 広域の平滑化だけ)。 */
		ZNPROPERTY(EditCondition = override_softMix) float softMix{ 0.0f };

		static constexpr float kMaxLimitEV{ 8.0f };

		/** 解決済みの値でパスを積む意味があるか。両 contrast が 1 のときは式が恒等なので積まない。 */
		[[nodiscard]] constexpr bool IsActive() const noexcept
		{
			return strength > 0.0f && !(shadowContrast == 1.0f && highlightContrast == 1.0f);
		}

		/**
		* 有限かどうか(ビット表現で判定する。値の比較で書くと浮動小数点の最適化設定で消えることがある)。
		*/
		[[nodiscard]] static constexpr bool IsFiniteValue(const float value) noexcept
		{
			return (std::bit_cast<uint32_t>(value) & 0x7F800000u) != 0x7F800000u;
		}

		/**
		* 範囲と有限値を保証した値(パスが読む直前に通す)。非有限は既定値へ戻し、有限な範囲外は上下限へ寄せる。
		* フラグは解決済みの設定では意味を持たないのでそのまま。
		*/
		[[nodiscard]] constexpr LocalExposureParams Sanitized() const noexcept
		{
			const LocalExposureParams defaults{};
			LocalExposureParams result{ *this };
			result.strength = FixValue(strength, defaults.strength, 0.0f, 1.0f);
			result.shadowContrast = FixValue(shadowContrast, defaults.shadowContrast, 0.0f, 1.0f);
			result.highlightContrast = FixValue(highlightContrast, defaults.highlightContrast, 0.0f, 1.0f);
			result.maxBrightenEV = FixValue(maxBrightenEV, defaults.maxBrightenEV, 0.0f, kMaxLimitEV);
			result.maxDarkenEV = FixValue(maxDarkenEV, defaults.maxDarkenEV, 0.0f, kMaxLimitEV);
			result.softMix = FixValue(softMix, defaults.softMix, 0.0f, 1.0f);
			return result;
		}

		static constexpr void BlendOverridden(LocalExposureParams& dst, const LocalExposureParams& src, const float alpha) noexcept
		{
			// 補間の前に両側を範囲内の有限値にする: BlendLinear は current + (target - current) * alpha なので、下位の層が
			// NaN だと上位の層が alpha 1 で上書きしても NaN が残り、巨大な有限値(1e8 など)だと桁落ちで target が消える。
			// 非有限の src は「その項目を主張しない」と同じに扱う。
			constexpr auto blend = [](float& current, const float target, const float fallback, const float low, const float high,
				const float a) constexpr noexcept
			{
				if (!IsFiniteValue(target)) { return; }
				current = pp::BlendLinear(FixValue(current, fallback, low, high), FixValue(target, fallback, low, high), a);
			};
			const LocalExposureParams defaults{};
			if (src.override_strength) { blend(dst.strength, src.strength, defaults.strength, 0.0f, 1.0f, alpha); }
			if (src.override_shadowContrast) { blend(dst.shadowContrast, src.shadowContrast, defaults.shadowContrast, 0.0f, 1.0f, alpha); }
			if (src.override_highlightContrast) { blend(dst.highlightContrast, src.highlightContrast, defaults.highlightContrast, 0.0f, 1.0f, alpha); }
			if (src.override_maxBrightenEV) { blend(dst.maxBrightenEV, src.maxBrightenEV, defaults.maxBrightenEV, 0.0f, kMaxLimitEV, alpha); }
			if (src.override_maxDarkenEV) { blend(dst.maxDarkenEV, src.maxDarkenEV, defaults.maxDarkenEV, 0.0f, kMaxLimitEV, alpha); }
			if (src.override_softMix) { blend(dst.softMix, src.softMix, defaults.softMix, 0.0f, 1.0f, alpha); }
		}

		/** 非有限は fallback、有限な範囲外は上下限へ寄せる。 */
		[[nodiscard]] static constexpr float FixValue(const float value, const float fallback, const float low, const float high) noexcept
		{
			if (!IsFiniteValue(value)) { return fallback; }
			return value < low ? low : (value > high ? high : value);
		}
	};
}
