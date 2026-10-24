#pragma once
#include <ZnRenderer/PostProcess/PostProcessParamsCommon.h>

namespace zen
{
	/**
	* Bloom の設定(しきい値なしの低強度合成が既定。Bloom.slang)。
	* 形式は PostProcessParamsCommon.h を参照。フラグなし = maxMipCount / karisAverage(品質)。
	*/
	ZNSTRUCT()
	struct ZNRENDERER_API BloomParams final
	{
		ZEN_REFLECT_BODY_VALUE()

		ZNPROPERTY(InlineEditConditionToggle) bool override_strength : 1 { false };
		ZNPROPERTY(InlineEditConditionToggle) bool override_radius : 1 { false };
		ZNPROPERTY() bool karisAverage{ true }; // 初段ダウンサンプルの火の粉抑制(1 バイトの値はフラグの直後 = パディングを共有する)

		ZNPROPERTY(EditCondition = override_strength) float strength{ 0.04f };   // 合成の混合率(lerp(scene, bloom, strength))
		ZNPROPERTY(EditCondition = override_radius) float radius{ 0.85f };     // アップサンプル蓄積のオクターブ減衰
		ZNPROPERTY() uint32_t maxMipCount{ 6 }; // ピラミッドの最大段数(半解像度から)

		/** 解決済みの値でパスを積む意味があるか(Effect ごとの表現差を隠す。登録簿の concept が要求)。 */
		[[nodiscard]] constexpr bool IsActive() const noexcept { return strength > 0.0f; }

		static constexpr void BlendOverridden(BloomParams& dst, const BloomParams& src, const float alpha) noexcept
		{
			if (src.override_strength) { dst.strength = pp::BlendLinear(dst.strength, src.strength, alpha); }
			if (src.override_radius) { dst.radius = pp::BlendLinear(dst.radius, src.radius, alpha); }
		}
	};
}
