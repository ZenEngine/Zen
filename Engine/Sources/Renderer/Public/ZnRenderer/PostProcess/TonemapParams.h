#pragma once
#include <ZnRenderer/PostProcess/PostProcessParamsCommon.h>

namespace zen
{
	/** トーンマップの設定。exposure はトーンマップ前に乗じる露出(将来は自動露出が毎フレーム書く)。 */
	ZNSTRUCT()
	struct ZNRENDERER_API TonemapParams final
	{
		ZEN_REFLECT_BODY_VALUE()

		// マニュアル露出(自動露出 OFF 時のみ使用。既定は自動=ON)。物理単位化に伴い旧「基準 10」の
		// チューニングは撤廃。ライトのプリ露出(RenderSceneBinder)で晴天日中がほぼ中間グレーに載るため既定 1.0。
		// 本経路は自動露出([[AutoExposurePass]])で、これはあくまでフォールバック(シーン毎に調整前提)。
		ZNPROPERTY() float exposure{ 1.0f };

		// 上書きできる項目なし(exposure は自動露出 OFF 時のフォールバックで、露出の演出は ExposureParams /
		// AutoExposureParams 側)。
		/** 解決済みの値でパスを積む意味があるか(Effect ごとの表現差を隠す。登録簿の concept が要求)。 */
		[[nodiscard]] constexpr bool IsActive() const noexcept { return true; }

		static constexpr void BlendOverridden(TonemapParams&, const TonemapParams&, float) noexcept {}
	};
}
