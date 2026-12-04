#pragma once
#include <ZnRenderer/PostProcess/PostProcessParamsCommon.h>

namespace zen
{
	/** トーンマップの演算子。値はシェーダの定数(Tonemap.slang の tonemapOperator)と同じ。 */
	ZNENUM()
	enum class TonemapOperator : uint8_t
	{
		Gt = 1,    // GT(Uchimura 2017)
		Aces2 = 2, // ACES 2.0(フル出力変換。既定)
		Ucs = 3,   // UCS(SDR と HDR で中間調の絶対輝度を揃える。Docs/Design/HdrOutput.md §4)
	};

	/**
	* トーンマップ(HDR のシーンカラーを表示の範囲へ写す演算子の選択)。場面の見た目の値なので、ポストプロセスの設定が持つ
	* (PostProcessVolume / カメラで上書きできる)。露出は ExposureParams、トーンマップ直前の色の調整は ColorGradingParams。
	* CVar r.Tonemap は開発用の強制で、0(既定)のときはここの値を使う。
	*/
	ZNSTRUCT()
	struct ZNRENDERER_API TonemapParams final
	{
		ZEN_REFLECT_BODY_VALUE()

		ZNPROPERTY(InlineEditConditionToggle) bool override_tonemapOperator : 1 { false };

		ZNPROPERTY(EditCondition = override_tonemapOperator) TonemapOperator tonemapOperator{ TonemapOperator::Aces2 };

		/** 解決済みの値でパスを積む意味があるか(トーンマップは常に掛ける。登録簿の concept が要求)。 */
		[[nodiscard]] constexpr bool IsActive() const noexcept { return true; }

		/** 範囲外の値(壊れた資産・将来消した演算子)は既定の演算子に直す。 */
		[[nodiscard]] constexpr TonemapParams Sanitized() const noexcept
		{
			TonemapParams r{ *this };
			if (tonemapOperator != TonemapOperator::Gt && tonemapOperator != TonemapOperator::Aces2 && tonemapOperator != TonemapOperator::Ucs)
			{
				r.tonemapOperator = TonemapOperator::Aces2;
			}
			return r;
		}

		static constexpr void BlendOverridden(TonemapParams& dst, const TonemapParams& src, const float alpha) noexcept
		{
			// 演算子は離散(Volume の境界で段差になる。滑らかに変えたい見た目は ColorGradingParams で混ぜる)。
			if (src.override_tonemapOperator) { dst.tonemapOperator = pp::BlendStep(dst.tonemapOperator, src.Sanitized().tonemapOperator, alpha); }
		}
	};
}
