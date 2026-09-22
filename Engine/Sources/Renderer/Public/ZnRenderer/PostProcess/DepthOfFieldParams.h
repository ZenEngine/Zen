#pragma once
#include <ZnRenderer/PostProcess/PostProcessParamsCommon.h>

namespace zen
{
	/**
	* 被写界深度(Docs/Design/PostProcessDofMotionBlur.md)。物理カメラで指定する: 薄レンズ近似で
	* CoC = (f²/N)/(S−f) · |d−S|/d(mm)→ センサー幅で px 化。無効時はパスを積まない。
	*/
	ZNSTRUCT()
	struct ZNRENDERER_API DepthOfFieldParams final
	{
		ZEN_REFLECT_BODY_VALUE()

		ZNPROPERTY() bool override_enabled : 1 { false };
		ZNPROPERTY() bool override_focusDistance : 1 { false };
		ZNPROPERTY() bool override_fStop : 1 { false };
		ZNPROPERTY() bool override_bladeCount : 1 { false };
		ZNPROPERTY() bool override_bladeRotation : 1 { false };
		ZNPROPERTY() bool override_vignetteStrength : 1 { false };
		ZNPROPERTY() bool override_scatterThreshold : 1 { false };

		ZNPROPERTY() bool enabled{ false };
		ZNPROPERTY() float focusDistance{ 5.0f };   // 合焦距離 S(m)
		ZNPROPERTY() float fStop{ 2.8f };           // F 値 N(小さいほど浅い)
		ZNPROPERTY() float focalLengthMm{ 50.0f };  // 焦点距離 f(mm)
		ZNPROPERTY() float sensorWidthMm{ 36.0f };  // センサー幅(mm。フルサイズ 36)
		ZNPROPERTY() float maxCocPixels{ 24.0f };   // CoC の上限(全解像度 px)
		ZNPROPERTY() uint32_t bladeCount{ 6 };      // 絞り羽根の枚数(0 or <3 = 円)
		ZNPROPERTY() float bladeRotation{ 0.0f };   // 羽根の回転(rad)
		ZNPROPERTY() float vignetteStrength{ 0.4f };// 口径食(0 = なし。画面端でボケが猫目に欠ける)
		ZNPROPERTY() float scatterThreshold{ 4.0f };// 輝点 scatter の輝度閾値(線形 HDR。0 = scatter なし)
		ZNPROPERTY() float temporalBlend{ 0.7f };   // far/near 層の時間蓄積(0 = なし)

		// フラグなし: focalLengthMm / sensorWidthMm(投影を決めるカメラ光学。正本はカメラ)、
		//             maxCocPixels / temporalBlend(品質)。
		/** 解決済みの値でパスを積む意味があるか(Effect ごとの表現差を隠す。登録簿の concept が要求)。 */
		[[nodiscard]] constexpr bool IsActive() const noexcept { return enabled; }

		static constexpr void BlendOverridden(DepthOfFieldParams& dst, const DepthOfFieldParams& src, const float alpha) noexcept
		{
			// enabled は離散なので境界で効果が突然出入りする。滑らかにするには強度(amount)を中立値 0 で持たせる
			// (Docs/Design/PostProcessVolume.md §6。未実装)。
			if (src.override_enabled) { dst.enabled = pp::BlendStep(dst.enabled, src.enabled, alpha); }
			if (src.override_focusDistance) { dst.focusDistance = pp::BlendReciprocal(dst.focusDistance, src.focusDistance, alpha); } // diopter 空間
			if (src.override_fStop) { dst.fStop = pp::BlendLinear(dst.fStop, src.fStop, alpha); }
			if (src.override_bladeCount) { dst.bladeCount = pp::BlendStep(dst.bladeCount, src.bladeCount, alpha); }
			if (src.override_bladeRotation) { dst.bladeRotation = pp::BlendLinear(dst.bladeRotation, src.bladeRotation, alpha); }
			if (src.override_vignetteStrength) { dst.vignetteStrength = pp::BlendLinear(dst.vignetteStrength, src.vignetteStrength, alpha); }
			if (src.override_scatterThreshold) { dst.scatterThreshold = pp::BlendLinear(dst.scatterThreshold, src.scatterThreshold, alpha); }
		}
	};
}
