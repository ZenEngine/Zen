#pragma once
#include <ZnRenderer/PostProcess/PostProcessParamsCommon.h>

namespace zen
{
	ZNENUM()
	enum class ExposureMode : uint8_t
	{
		Auto = 0, // ヒストグラム自動露出(r.AutoExposure が全体スイッチ)
		Manual,   // 固定露出(アセットプレビュー等、カメラ移動で明るさが揺れてほしくない view)
	};

	ZNSTRUCT()
	struct ZNRENDERER_API ExposureParams final
	{
		ZEN_REFLECT_BODY_VALUE()

		ZNPROPERTY() bool override_mode : 1 { false };
		ZNPROPERTY() bool override_manualEV100 : 1 { false };

		ZNPROPERTY() ExposureMode mode{ ExposureMode::Auto };
		/**
		* Manual 時の **物理 EV100**(実世界の露出値。16 ≈ 快晴日中)。線形露出への変換は
		* 自動露出と同じ経路(PhysicalEv100ToMeasurement → ExposureFromEv100)を通る。
		* 旧実装はプリ露出のシフトを掛けておらず、名前に反して計測空間の値だった
		* (既定 0 が実質 物理 16 相当)。既定値はその見た目を保つよう物理 16 へ置き直してある。
		*/
		ZNPROPERTY() float manualEV100{ 16.0f };

		/** 解決済みの値でパスを積む意味があるか(Effect ごとの表現差を隠す。登録簿の concept が要求)。 */
		[[nodiscard]] constexpr bool IsActive() const noexcept { return true; }

		static constexpr void BlendOverridden(ExposureParams& dst, const ExposureParams& src, const float alpha) noexcept
		{
			// mode は離散(Auto ⇔ Manual の切替は段差になる。滑らかな演出は Auto のまま補正 EV を混ぜる)。
			if (src.override_mode) { dst.mode = pp::BlendStep(dst.mode, src.mode, alpha); }
			if (src.override_manualEV100) { dst.manualEV100 = pp::BlendLinear(dst.manualEV100, src.manualEV100, alpha); } // EV のまま線形
		}
	};
}
