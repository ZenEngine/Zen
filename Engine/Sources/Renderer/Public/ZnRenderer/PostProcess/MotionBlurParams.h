#pragma once
#include <ZnRenderer/PostProcess/PostProcessParamsCommon.h>

namespace zen
{
	/** モーションブラー(同上)。速度は 1 フレーム分の再投影差 × シャッター開放割合。 */
	ZNSTRUCT()
	struct ZNRENDERER_API MotionBlurParams final
	{
		ZEN_REFLECT_BODY_VALUE()

		ZNPROPERTY() bool override_enabled : 1 { false };
		ZNPROPERTY() bool override_shutterFraction : 1 { false };

		ZNPROPERTY() bool enabled{ false };
		ZNPROPERTY() float shutterFraction{ 0.5f }; // 0.5 = 180° シャッター
		ZNPROPERTY() float maxRadiusPixels{ 20.0f };// ブラー半径上限(px。タイル幅 20 以下)
		ZNPROPERTY() uint32_t sampleCount{ 16 };    // 再構成サンプル数(偶数・4..64)

		// フラグなし: maxRadiusPixels / sampleCount(品質)。
		/** 解決済みの値でパスを積む意味があるか(Effect ごとの表現差を隠す。登録簿の concept が要求)。 */
		[[nodiscard]] constexpr bool IsActive() const noexcept { return enabled; }

		static constexpr void BlendOverridden(MotionBlurParams& dst, const MotionBlurParams& src, const float alpha) noexcept
		{
			if (src.override_enabled) { dst.enabled = pp::BlendStep(dst.enabled, src.enabled, alpha); }
			if (src.override_shutterFraction) { dst.shutterFraction = pp::BlendLinear(dst.shutterFraction, src.shutterFraction, alpha); }
		}
	};
}
