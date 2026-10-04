#pragma once
#include <cstdint>

namespace zen
{
	/** 表示先の出力形式。設計 = Docs/Design/HdrOutput.md。 */
	enum class DisplayOutputMode : uint8_t
	{
		Sdr,      // 8bit sRGB(従来)
		HdrScRgb, // R16G16B16A16_Float + scRGB(リニア Rec.709・1.0 = 80 nits)
		Hdr10,    // R10G10B10A2_Unorm + ST 2084(PQ)・Rec.2020
	};

	/**
	* view を表示する先の性質。**所有者は表示側**(UiRenderer が窓のスワップチェーンとディスプレイから毎フレーム決める)で、
	* view の永続設定(RenderViewSettings)ではない。サムネイル等の窓を持たない viewport は既定(SDR)のまま。
	*
	* 単位の約束: パイプラインの HDR 出力(HdrOutputColorProduct)は「表示リニア・1.0 = 100 nits・Rec.709 原色」。
	* peakNits はトーンマップの到達点、paperWhiteNits は SDR の内容(UI・オーバーレイ・置き換え表示)を HDR へ載せる明るさ。
	*/
	struct DisplayOutput final
	{
		DisplayOutputMode mode{ DisplayOutputMode::Sdr };
		float peakNits{ 1000.0f };
		float paperWhiteNits{ 200.0f };

		[[nodiscard]] constexpr bool IsHdr() const noexcept { return mode != DisplayOutputMode::Sdr; }
		[[nodiscard]] constexpr bool operator==(const DisplayOutput&) const noexcept = default;
	};
}
