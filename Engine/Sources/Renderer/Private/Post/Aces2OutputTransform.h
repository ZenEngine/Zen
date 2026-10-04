#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnCore/Math/Vector3.h>
#include <cstddef>
#include <cstdint>

namespace zen::aces2
{
	/**
	* ACES 2.0 出力変換(Output Transform)のパラメータ生成 + CPU リファレンス実装。
	*
	* 変換の骨格(ACES 2.0 リファレンス = ampas/aces-core の CTL。ここは OpenColorIO の ACES2 実装
	* (BSD-3-Clause, Copyright Contributors to the OpenColorIO Project)を移植したもの):
	*   シーンリニア RGB → Hellwig2022 CAM の JMh(明度 J・彩度 M・色相 h)
	*   → J にトーンスケール(Daniele Evo。mid-gray 0.18 → 10.013 nits)
	*   → クロマ圧縮(J の変化に追従して M を圧縮。到達ガマット(AP1)の境界 M を上限に)
	*   → ガマット圧縮(表示ガマットのカスプへ向けて JM 平面内で M を圧縮。滑らかな凸包近似)
	*   → JMh → 表示 RGB(表示リニア。**1.0 = 100 nits**。ピーク 100 の SDR では 1.0 = ピークと一致するが、HDR のピークでは
	*     明るい白がピーク / 100 に近づく = Docs/Design/HdrOutput.md §4)
	*
	* 色相依存の値(表示ガマットのカスプ・上側凸包ガンマ・到達 M)は初期化時に 360 色相分の表を作り、
	* 実行時はその表を色相で線形補間する。この表 + スカラー定数群が [[GpuParams]]/[[HueEntry]] で、
	* そのまま raw バッファへ置いてシェーダ(AcesTonemap.slang)が Load<T> で読む。**GPU 側は同レイアウトを
	* 手書きミラー**しているので、メンバの追加/並べ替えは両方同時に(全メンバ 16B 単位で曖昧さを排除)。
	*
	* CPU 参照実装([[Apply]])は表生成に必要な関数の再利用で成るもので、単体テストと将来の
	* 3D LUT ベイクの真実。シェーダとの等価性は RendererTests/Aces2OutputTransformTest が検証する。
	*/

	/** 色相表の長さ = 360(名目)+ 下ラップ 1 + 上ラップ 2(色相の周回補間を分岐なしで扱うための冗長エントリ)。 */
	inline constexpr uint32_t kHueTableNominal{ 360 };
	inline constexpr uint32_t kHueTableSize{ kHueTableNominal + 3 };
	inline constexpr uint32_t kHueTableFirstNominal{ 1 };
	inline constexpr uint32_t kHueTableUpperWrap{ kHueTableFirstNominal + kHueTableNominal }; // 361

	/** 色相表の 1 エントリ(GPU ミラー。32B ストライド)。 */
	struct alignas(16) HueEntry final
	{
		float hue{};         // このエントリの色相(度)。不等間隔(ガマット隅と到達原色の色相を必ず含む)
		float cuspJ{};       // 表示ガマットのカスプ J
		float cuspM{};       // 表示ガマットのカスプ M(smooth_cusps 分だけ膨らませ済み)
		float gammaTopInv{}; // 上側凸包の近似ガンマの逆数
		float reachM{};      // 到達ガマット(AP1)の J=limit_J_max における境界 M。**均等 1° 間隔**(hue と別グリッド)
		float pad0{};
		float pad1{};
		float pad2{};
	};
	static_assert(sizeof(HueEntry) == 32);

	/** スカラー/行列パラメータ(GPU ミラー。全メンバ 16B 単位)。 */
	struct alignas(16) GpuParams final
	{
		// 入力側(シーンリニア Rec.709 → CAM16 LMS(適応・スケール込み))。行ベクトル 3 本(w 未使用)。
		float inRgbToCam16[3][4]{};
		// 入力側 錐体応答 → Aab(A は白で 1 に正規化・a,b は 43·surround 倍)。
		float inConeToAab[3][4]{};
		// 出力側 Aab → 錐体応答。
		float outAabToCone[3][4]{};
		// 出力側 CAM16 LMS → 表示リニア RGB(Rec.709 D65)。
		float outCam16ToRgb[3][4]{};
		// cam: { F_L_n, cz, 1/cz, A_w_J }
		float cam[4]{};
		// tone: { g, t_1, s_2, m_2 }
		float tone[4]{};
		// shared: { limit_J_max, model_gamma_inv, 1/A_w_J, n_r }
		float shared[4]{};
		// chroma: { sat, sat_thr, compr, chroma_compress_scale }
		float chroma[4]{};
		// gamut: { mid_J, focus_dist, lower_hull_gamma_inv, 0 }
		float gamut[4]{};
		// hueSearch: { 探索範囲下限(負も可), 上限, 0, 0 }
		int32_t hueSearch[4]{};
	};
	static_assert(sizeof(GpuParams) == 16 * 18);

	/** GPU へそのまま置く連続ブロブ: [GpuParams][HueEntry × kHueTableSize]。 */
	struct alignas(16) Params final
	{
		GpuParams gpu{};
		HueEntry table[kHueTableSize]{};
	};
	static_assert(offsetof(Params, table) == sizeof(GpuParams));

	/**
	* SDR(表示ピーク peakLuminanceNits、既定 100 nits)・表示ガマット Rec.709/D65・入力 = シーンリニア
	* Rec.709(D65。AP0 へは Bradford で変換)のパラメータ一式を生成する。数 ms 程度(表探索。Debug ~10ms)。
	*/
	ZNRENDERER_API void BuildParams(Params& out, float peakLuminanceNits = 100.0f);

	/**
	* CPU リファレンス: シーンリニア Rec.709 → 表示リニア Rec.709(1.0 = 100 nits)。EOTF は含まない。
	* 露出は事前適用のこと。負値/超過は表示ガマット圧縮後もわずかに残り得るので呼び出し側で saturate。
	*/
	[[nodiscard]] ZNRENDERER_API Vector3f Apply(const Params& params, const Vector3f& sceneLinearRec709);
}
