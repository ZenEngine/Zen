#pragma once
#include <ZnRenderer/PostProcess/PostProcessParamsCommon.h>
#include <ZnRenderer/LightUnits.h> // kMiddleGray(露出基準の唯一の定義)

namespace zen
{
	/**
	* 自動露出の設定。EV100 は Frostbite(Lagarde & de Rousiers 2014)と同じ定義:
	*   EV100 = log2(avgLum * 100 / 12.5)
	* 露出への変換は middleGray 基準(ExposureFromEv100)で、写真式の 1/(1.2·2^EV100) は使わない。
	*
	* **単位は物理値**(輝度 = cd/m²・EV100 = 実世界の露出値)。シーンカラーはプリ露出
	* (kLightPreExposure)済みのため、シェーダへは FillConstants が log2(kLightPreExposure) ≈ -16 の
	* シフトで計測空間へ変換して渡す — ここの値を物理の直感(晴天=EV15 等)のまま書けるようにする。
	*/
	ZNSTRUCT()
	struct ZNRENDERER_API AutoExposureParams final
	{
		ZEN_REFLECT_BODY_VALUE()

		ZNPROPERTY() bool override_speedUp : 1 { false };
		ZNPROPERTY() bool override_speedDown : 1 { false };
		ZNPROPERTY() bool override_exposureCompensation : 1 { false };
		ZNPROPERTY() bool override_lowPercentile : 1 { false };
		ZNPROPERTY() bool override_highPercentile : 1 { false };
		ZNPROPERTY() bool override_minEv100 : 1 { false };
		ZNPROPERTY() bool override_maxEv100 : 1 { false };

		/**
		* 計測レンジの下端(物理 log2 輝度)。これ未満はレンジ下端へクランプして計測する。
		*
		* 値は**固定プリ露出 + RGBA16F の実効下限**で決まる。半精度の非正規化数は k·2^-24 なので
		* 相対精度 10% を保つには計測空間で 5.96e-7 以上が要り、kLightPreExposure = 1.5e-5 で割ると
		* 物理 0.040 cd/m² ≈ log2 -4.65。これより暗い値はシーンカラーへ保存する時点で潰れ、
		* 異なる輝度が同じ値になるので、ヒストグラム側で受けても情報は戻らない。
		* -5 ≈ 0.031 cd/m² ≈ 月明かりの地面。**ここを下げられるのは per-view 動的プリ露出を
		* 入れたときだけ**で、設定値だけ下げても嘘になる(旧既定 -14 がその状態だった)。
		*/
		ZNPROPERTY() float minLogLuminance{ -5.0f };

		/** 計測レンジの幅(EV)。[-5, +18] = 実効下限 〜 26 万 cd/m²(晴天スペキュラ余裕込み)。 */
		ZNPROPERTY() float logLuminanceRange{ 23.0f };

		/** 明所への適応速度(大きいほど速い)。人間の目は明順応の方が速い。 */
		ZNPROPERTY() float speedUp{ 3.0f };

		/** 暗所への適応速度。 */
		ZNPROPERTY() float speedDown{ 1.0f };

		/** 露出補正(EV。+で明るく写す)。 */
		ZNPROPERTY() float exposureCompensation{ 0.0f };

		/**
		* 計測に使う画素の範囲(累積比率)。既定は中央値をまたいで**対称**に取る —
		* [0.1, 0.9] の中心は 50 パーセンタイルで、系統的な偏りのない刈り込み平均になる。
		*
		* 対称が消すのは偏りだけで、二峰性の分布や構図変化による露出の揺れは残る。
		* 明部を優先する非対称な測光も設計としては有効(見せたい対象が明部にあるゲーム)。
		* ただし旧既定 [0.45, 0.95] はそれを意図したものではなく、0.6 から症状を追って下げた結果で、
		* 帯の中心が約 70 パーセンタイルにあった(明暗半々の画で 2.3 EV 明るく読む)。
		* 既定は原則的な対称に戻し、非対称は意図して選ぶ(2026-09)。
		*/
		ZNPROPERTY() float lowPercentile{ 0.1f };

		/** 上側の切り捨て(太陽ディスク・直射ハイライト等の外れ値対策)。lowPercentile と対称に保つ。 */
		ZNPROPERTY() float highPercentile{ 0.9f };

		/** 適応する EV100 の範囲(物理 EV100・演出上の下限/上限。-6=星明かり 〜 18=快晴の雪原)。 */
		ZNPROPERTY() float minEv100{ -6.0f };
		ZNPROPERTY() float maxEv100{ 18.0f };

		/** 測光輝度を写す先(トーンマップ前・線形)。既定 = kMiddleGray(0.18)。 */
		ZNPROPERTY() float middleGray{ kMiddleGray };

		// フラグなし: minLogLuminance / logLuminanceRange(固定プリ露出と RGBA16F の実効範囲で決まる。演出で動かさない)、
		//             middleGray(校正値)。
		/** 解決済みの値でパスを積む意味があるか(Effect ごとの表現差を隠す。登録簿の concept が要求)。 */
		[[nodiscard]] constexpr bool IsActive() const noexcept { return true; }

		static constexpr void BlendOverridden(AutoExposureParams& dst, const AutoExposureParams& src, const float alpha) noexcept
		{
			if (src.override_speedUp) { dst.speedUp = pp::BlendLinear(dst.speedUp, src.speedUp, alpha); }
			if (src.override_speedDown) { dst.speedDown = pp::BlendLinear(dst.speedDown, src.speedDown, alpha); }
			if (src.override_exposureCompensation) { dst.exposureCompensation = pp::BlendLinear(dst.exposureCompensation, src.exposureCompensation, alpha); } // EV のまま線形
			if (src.override_lowPercentile) { dst.lowPercentile = pp::BlendLinear(dst.lowPercentile, src.lowPercentile, alpha); }
			if (src.override_highPercentile) { dst.highPercentile = pp::BlendLinear(dst.highPercentile, src.highPercentile, alpha); }
			if (src.override_minEv100) { dst.minEv100 = pp::BlendLinear(dst.minEv100, src.minEv100, alpha); }
			if (src.override_maxEv100) { dst.maxEv100 = pp::BlendLinear(dst.maxEv100, src.maxEv100, alpha); }
		}
	};
}
