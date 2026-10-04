#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnCore/Math/Vector3.h>

namespace zen::ucstonemap
{
	/**
	* UCS トーンマップ(r.Tonemap 3)のパラメータ生成 + CPU 参照実装。
	*
	* チャンネルごとのカーブ(収束するショルダー)で作った色と、均等色空間 ICtCp で明るさに応じて彩度を落とした色を
	* 混ぜる。SDR は「紙白 kSdrPaperWhiteNits の HDR」として同じ処理を通し、最後に 100 / 紙白 を掛けて sRGB の
	* 1.0 = 100 nits 系へ戻す(中間調の絶対輝度が SDR と HDR で揃う)。
	*
	* 単位: 入出力ともリニア Rec.2020・1.0 = 100 nits(表示リニアの基準)。GPU 版は
	* Engine/Shaders/Private/ZnShaders/PostProcess/UcsTonemap.slang で、[[Params]] はその UcsTonemapParams と
	* 同じ並び(手書きミラー。並べ替えは両方同時に)。等価性は RendererTests/UcsToneMappingTest が検証する。
	* 設計 = Docs/Design/HdrOutput.md §4。
	*/

	/** SDR 出力で 1.0 が相当すると仮定する輝度(nits)。SDR の画面は 1.0 を 100 nits より明るく出すため。 */
	inline constexpr float kSdrPaperWhiteNits{ 250.0f };
	/** HDR で受け付けるピークの範囲(nits)。下限はカーブの係数が kSdrPaperWhiteNits を前提に決められているため。 */
	inline constexpr float kMinHdrPeakNits{ 250.0f };
	inline constexpr float kMaxHdrPeakNits{ 10000.0f };

	/** GPU ミラー(16B 単位 × 3)。 */
	struct alignas(16) Params final
	{
		float peak{};          // 出力のピーク(1.0 = 100 nits)
		float midPoint{};
		float linearSection{};
		float toeStrength{};
		float kA{};
		float kB{};
		float kC{};
		float blendRatio{};
		float fadeStart{};
		float fadeEnd{};
		float peakUcsI{};      // ピーク白の ICtCp の I
		float outputScale{};   // SDR = 100 / kSdrPaperWhiteNits、HDR = 1
	};
	static_assert(sizeof(Params) == 48);

	/** HDR 出力用。peakNits は [kMinHdrPeakNits, kMaxHdrPeakNits] に丸める。 */
	[[nodiscard]] ZNRENDERER_API Params MakeHdrParams(float peakNits);
	/** SDR 出力用(結果は [0,1]。sRGB の OETF をそのまま掛けられる)。 */
	[[nodiscard]] ZNRENDERER_API Params MakeSdrParams();

	/** CPU 参照: リニア Rec.2020(1.0 = 100 nits)→ トーンマップ後のリニア Rec.2020。 */
	[[nodiscard]] ZNRENDERER_API Vector3f Apply(const Params& params, const Vector3f& rgb2020);
	/** リニア Rec.2020 → ICtCp(テスト用に公開)。 */
	[[nodiscard]] ZNRENDERER_API Vector3f RgbToICtCp(const Vector3f& rgb2020);
}
